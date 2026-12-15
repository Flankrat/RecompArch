// SPDX-License-Identifier: GPL-2.0-only
// CPU-level runtime support for recompiled code: indirect calls, SPRs, timebase,
// decrementer, MSR and assorted rarely used instructions.
#include "hot_code.h"
#include "ppc_context.h"
#include "cpu.h"
#include "discovered.h"
#include "../gecko/gecko.h"
#include "../config.h"
#include "../log.h"
#include "../kernel/memory.h"
#include "../kernel/threads.h"
#include "../region.h"
#include "../platform/platform.h"

#include "../install/releases.h"
#include "../game_addrs.h"
#include "../ios/disc.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdio>
#include <filesystem>
#include <format>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

static constexpr uint32_t CODE_BEGIN = 0x80003000;   // GameCube DOLs start at 0x80003100, Wii ones at 0x80004000
static constexpr uint32_t CODE_END_MIN = 0x80700000;
// The end of main.dol's recompiled code, for the function table: past the highest function
// the game library registers (UseCodeTable), at least CODE_END_MIN. It was the fixed
// 0x80700000: Kirby's Epic Yarn's main.dol runs to 807E3420, and every function above that
// line (its sound code among them) was "not recompiled" and ran in the interpreter, however
// often the build recompiled it.
static uint32_t s_codeEnd = CODE_END_MIN;
static std::vector<PPCFunc> s_table;
// Code a game runs from its virtual memory, below the RAM mirrors (a program stored inside
// main.dol that the game copies there: tools/dol.py embedded_dol; Rogue Squadron II's at
// 0x7FC00000, III's at 0x7F200000). On the hardware the game's pager brings each page in on
// an instruction fault; its code is recompiled at those addresses, so it runs without that.
static uint32_t s_virtBegin = 0, s_virtEnd = 0;
static std::vector<PPCFunc> s_virtTable;

// A module the game links at run time (Black Knight's HOME menu .rso, Zero Gravity's
// _MAIN.REL), recompiled at its link address. Its functions are
// used only once the code in guest memory is verified to be that exact image.
static std::vector<PPCFunc> s_rsoTable;
static uint32_t s_rsoBegin = 0, s_rsoEnd = 0;   // empty unless the release's module is recompiled
static int s_rsoState = 0;   // 0 unchecked, 1 verified, <0 mismatch (re-check countdown)
// The name Cpu_ModuleAt gives that module (its build files are out/<ID>/rso_*: tools/modules.py
// write_module), and tools/hot_entry.py --module takes for it (RSO_MODULE)
static constexpr const char* kRsoModule = "rso";

// Moves on each time what is known about the modules in memory may have changed (which module is
// linked where, whether its code is the recompiled one): cpu.h Cpu_ModuleGeneration. (Here, above
// RsoVerified, which moves it on too.)
static uint32_t s_modGen = 0;
uint32_t Cpu_ModuleGeneration() { return s_modGen; }

static bool RsoVerified()
{
    if (s_rsoState > 0) return true;
    if (s_rsoState < 0 && ++s_rsoState < 0) return false;
    const uint8_t* p = g_base + s_rsoBegin;
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < s_rsoEnd - s_rsoBegin; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    if (h == Region_Code().rsoTextHash)
    {
        s_rsoState = 1;
        s_modGen++;   // (Cpu_ModuleAt reports it from now on: what HotCode_Escape learned before is stale)
        LOG_INFO("linked module at {:08x} matches the recompiled image", s_rsoBegin);
        return true;
    }
    static bool warned = false;
    if (!warned) { warned = true; LOG_INFO("linked module at {:08x} differs from the recompiled image; interpreting it", s_rsoBegin); }
    s_rsoState = -100000;
    return false;
}

// Modules that take turns at the same place (one .rel per area; PPCRegionCode::modules).
// Which one is linked there is found from the code in memory: on the first call into the
// modules' range after the game's module list changed (a module linked or unlinked), each
// module covering the address is hashed against its recompiled image. The one that matches
// is used until the list changes again; none matching means the interpreter runs it.
struct SwapModule
{
    const PPCModuleCode* code;
    std::vector<PPCFunc> table;   // by (address - textBegin) / 4
    int state = 0;                // 0 unchecked, 1 in memory, -1 not in memory
};
static std::vector<SwapModule> s_mods;
static uint32_t s_modsLo = 0, s_modsHi = 0;   // the range all of them cover
static uint64_t s_modsListSig = 0;            // the module list when the states were worked out

// The OS's list of linked modules (head at 0x800030C8): their headers and ids
static uint64_t LinkedModulesSignature()
{
    uint64_t sig = 0x9E3779B97F4A7C15ull;
    int guard = 0;
    for (uint32_t m = Read32(0x800030C8); m >= 0x80000000 && m < 0x80000000 + MEM1_SIZE && guard < 64; m = Read32(m + 4), guard++)
        sig = (sig ^ (((uint64_t)Read32(m) << 32) | m)) * 0x100000001B3ull;
    return sig;
}

static PPCFunc SwapModuleLookup(uint32_t addr)
{
    uint64_t sig = LinkedModulesSignature();
    if (sig != s_modsListSig)
    {
        s_modsListSig = sig;
        for (auto& m : s_mods) m.state = 0;
        s_modGen++;
    }
    for (auto& m : s_mods)
    {
        if (addr < m.code->textBegin || addr >= m.code->textEnd || m.state < 0) continue;
        if (m.state == 0)
        {
            const uint8_t* p = g_base + m.code->textBegin;
            uint64_t h = 0xCBF29CE484222325ull;
            for (uint32_t i = 0; i < m.code->textEnd - m.code->textBegin; i++) h = (h ^ p[i]) * 0x100000001B3ull;
            m.state = h == m.code->textHash ? 1 : -1;
            s_modGen++;
            if (m.state > 0) LOG_INFO("module {} is linked at {:08x}: using its recompiled code", m.code->name, m.code->textBegin);
        }
        if (m.state > 0) return m.table[(addr - m.code->textBegin) / 4];
    }
    return nullptr;
}

// Modules recompiled for any load address (PPCRegionCode::relModules, tools/rel_modules.py).
// The game links each wherever its memory allows; the OS's module list says where. A call
// into module memory looks up which linked module covers the address; the first time a
// module is seen at a place its code is checked against the recompiled one (the hash leaves
// out the words the game's linker fills in, so it holds at any address) and its
// g_ppcModDelta entry (the game library's, ppc_context.h) is set to where it is. A module
// that doesn't match is interpreted.
struct RelModule
{
    const PPCRelModule* code;
    std::vector<PPCFunc> table;   // by (stand-in address - textBegin) / 4
};
struct RelActive
{
    uint32_t header, id, secInfo;   // the module's header in memory (checked on each use)
    uint32_t lo, hi;                // its code there
    RelModule* mod;                 // nullptr: not recompiled (or different code)
    bool recheck = false;           // the game invalidated its code (icbi): compare it again
};
static std::vector<RelModule> s_rel;
static std::unordered_multimap<uint32_t, RelModule*> s_relById;
static std::vector<RelActive> s_relActive;
static uint64_t s_relListSig = 1;   // the module list when s_relActive was made
// s_relActive was made while a module was still being linked (left out of it): look again
// on the next lookup, since finishing the link doesn't change the list's signature (a
// plugin's hook can call into a module before the game has linked it)
static bool s_relPending = false;
static std::unordered_map<uint64_t, bool> s_relChecked;   // (id, code address, candidate) -> code matched

// The key of one comparison: a module id at an address with one recompiled module of that id.
// Per candidate: Project+ has its own versions of some modules beside the disc's, with the
// same id and size (ft_pit, ft_ness); a miss against the disc's file must not stand for the
// SD card's too (it did: those fighters ran in the interpreter)
static uint64_t RelKey(uint32_t id, uint32_t lo, const RelModule* rm)
{
    return ((uint64_t)((rm ? rm->code->deltaIndex + 1 : 0) & 0xFFFF) << 48) | ((uint64_t)(id & 0xFFFF) << 32) | lo;
}

static bool RelModuleMatches(const RelModule& m, uint32_t lo)
{
    const PPCRelModule& c = *m.code;
    // inside MEM1 or MEM2
    uint64_t end = (uint64_t)lo + (c.textEnd - c.textBegin);
    if (!((lo >= 0x80000000 && end <= 0x80000000ull + MEM1_SIZE) || (lo >= 0x90000000 && end <= 0x90000000ull + MEM2_SIZE)))
        return false;
    uint64_t h = 0xCBF29CE484222325ull;
    const uint8_t* p = g_base + lo;
    for (uint32_t i = 0, k = 0, n = (c.textEnd - c.textBegin) / 4; i < n; i++)
    {
        bool masked = k < c.maskedCount && c.masked[k] == i;
        if (masked) k++;
        for (int b = 0; b < 4; b++) h = (h ^ (masked ? 0 : p[4 * i + b])) * 0x100000001B3ull;
    }
    return h == c.hash;
}

static bool CompiledPatchSite(const std::string& key);

// A recompiled module whose code in memory differs: notes the hooks a plugin loader put in
// it (Discovered_NotePatch, for the next build): branches out of the module where the
// linker put none (its own branches stay inside it; the ones to other code are
// linker-filled, so masked; a patch site the build checks is masked too). Returns how many.
static size_t NoteModuleHooks(const RelModule& m, uint32_t lo)
{
    const PPCRelModule& c = *m.code;
    uint32_t hi = lo + (c.textEnd - c.textBegin);
    std::vector<std::pair<uint32_t, uint32_t>> hooks;   // (stand-in address, word)
    for (uint32_t i = 0, k = 0, n = (c.textEnd - c.textBegin) / 4; i < n; i++)
    {
        if (k < c.maskedCount && c.masked[k] == i) { k++; continue; }
        uint32_t at = lo + 4 * i, w = Read32(at);
        if (w >> 26 != 18 || (w & 2)) continue;
        uint32_t t = at + (uint32_t)((int32_t)((w & 0x03FFFFFC) << 6) >> 6);
        if (t >= lo && t < hi) continue;
        hooks.push_back({ c.textBegin + 4 * i, w });
    }
    // many: not hooks but a different file of the same size (a mod's own version)
    if (hooks.size() > 64) return hooks.size();
    for (auto [canon, w] : hooks)
        if (!CompiledPatchSite(std::format("{} {:08x}", c.name, canon))) Discovered_NotePatch(canon, w, c.name);
    return hooks.size();
}

// RECOMP_INTERPRET_MODULES=name,name (or *): run those modules in the interpreter even though
// they are recompiled. For finding which module's recompiled code misbehaves.
static bool RelInterpretAnyway(const char* name)
{
    static const std::string list = [] { const char* e = getenv("RECOMP_INTERPRET_MODULES"); return e ? "," + std::string(e) + "," : std::string(); }();
    return !list.empty() && (list == ",*," || list.find("," + std::string(name) + ",") != std::string::npos);
}

// Rebuilds the list of linked modules and which recompiled module each one is.
static void RelRefresh()
{
    s_relActive.clear();
    s_relPending = false;
    s_modGen++;
    int guard = 0;
    for (uint32_t m = Read32(0x800030C8); m >= 0x80000000 && m < 0x80000000 + MEM1_SIZE && guard < 256; m = Read32(m + 4), guard++)
    {
        uint32_t id = Read32(m), n = Read32(m + 0x0C), info = Read32(m + 0x10);
        // its code: the executable sections (contiguous)
        uint32_t lo = 0xFFFFFFFF, hi = 0;
        for (uint32_t i = 0; i < n && i < 64 && info >= 0x80000000; i++)
        {
            uint32_t off = Read32(info + 8 * i), size = Read32(info + 8 * i + 4);
            if ((off & 1) && size) { lo = std::min(lo, off & ~1u); hi = std::max(hi, (off & ~1u) + size); }
        }
        // a module still being linked has section offsets, not addresses, in its table yet
        // (e.g. 000000cc): not checked until it has them, or it would be reported as different
        if (hi <= lo || lo < 0x80000000)
        {
            if (hi > lo) s_relPending = true;   // has code, not linked yet
            continue;
        }
        RelActive a{ m, id, info, lo, hi, nullptr };
        auto range = s_relById.equal_range(id);
        for (auto it = range.first; it != range.second && !a.mod; ++it)
        {
            RelModule* rm = it->second;
            if (rm->code->textEnd - rm->code->textBegin != hi - lo || RelInterpretAnyway(rm->code->name)) continue;
            uint64_t key = RelKey(id, lo, rm);
            auto c = s_relChecked.find(key);
            bool ok = c != s_relChecked.end() ? c->second : (s_relChecked[key] = RelModuleMatches(*rm, lo));
            if (!ok) continue;
            a.mod = rm;
            uint32_t delta = lo - rm->code->textBegin;
            if (g_ppcModDelta[rm->code->deltaIndex] != delta)
            {
                g_ppcModDelta[rm->code->deltaIndex] = delta;
                LOG_INFO("module {} (id {}) is linked at {:08x}: using its recompiled code", rm->code->name, id, lo);
            }
        }
        if (!a.mod && range.first != range.second && !s_relChecked.count(((uint64_t)id << 32) | 1))
        {
            s_relChecked[((uint64_t)id << 32) | 1] = true;
            LOG_INFO("module id {} at {:08x} differs from the recompiled one: interpreting it", id, lo);
            // the same file, hooked by a plugin loader before it was first used: its hooks
            for (auto it = range.first; it != range.second; ++it)
                if (it->second->code->textEnd - it->second->code->textBegin == hi - lo)
                    NoteModuleHooks(*it->second, lo);
            // RECOMP_DUMP_MISMATCH=1: save its code as it is in memory, to compare with the
            // recompiled module (which words differ: a code list's write, a different file)
            if (getenv("RECOMP_DUMP_MISMATCH"))
                if (FILE* f = fopen(std::format("mismatch_{}_{:08x}.bin", id, lo).c_str(), "wb"))
                {
                    fwrite(g_base + lo, 1, hi - lo, f);
                    fclose(f);
                }
        }
        s_relActive.push_back(a);
    }
}

// ---- Wii .rso modules recompiled for any load address (tools/rel_modules.py
// link_canonical_rso; their PPCRelModule::moduleId is PPC_RSO_MODULE_ID). The RSO library
// keeps no list we can read (Metroid Prime Trilogy leaves the headers' next/prev links 0), so
// a linked module is found by its header in memory: once linked, the header's section table
// pointer (+0x0C) is the address right after the header (header + 0x58), and the table holds
// where each section is (the code: the prolog's section, header byte +0x20). The RSO linker
// writes each relocation and invalidates its line (MPT's 804f2798: DCFlushRange and
// ICInvalidateRange per word), so ppc_icbi notes the 64 KiB blocks it wrote to, and the next
// lookup looks for headers there (RsoScanDirty). A module's code is compared with the
// recompiled ones of its size by the masked hash, like a .rel's, and its g_ppcModDelta entry
// set to where it is. Dolphin's Core/Debugger/RSO.cpp reads linked headers the same way.
struct RsoActive
{
    uint32_t header, secInfo, lo, hi;   // its header, section table and code in memory
    RelModule* mod;                     // nullptr: not recompiled, or different code (interpreted)
    bool recheck = false;               // relocations were written into it since: compare again
    bool headerless = false;            // its header was reused after linking, its code is still there
};
static std::vector<RelModule*> s_rsoMods;          // the recompiled .rso modules (in s_rel)
static std::vector<RsoActive> s_rsoActive;
static std::unordered_set<uint32_t> s_rsoDirty;    // 64 KiB blocks (addr >> 16) invalidated since the last look
static uint32_t s_rsoReach = 0;                    // the farthest a module's code ends after its header
static std::unordered_set<uint32_t> s_rsoProbed;   // addresses looked back from (RsoProbe)

static bool InRam(uint32_t lo, uint32_t size)
{
    uint64_t end = (uint64_t)lo + size;
    return (lo >= 0x80000000 && end <= 0x80000000ull + MEM1_SIZE) || (lo >= 0x90000000 && end <= 0x90000000ull + MEM2_SIZE);
}

// A linked .rso header at h: its section table and code range. (Its version is 1, the table
// pointer is h + 0x58, the code section's entry is inside the table and the code follows the
// header closely: the file's layout, with offsets made addresses.)
static bool RsoHeaderAt(uint32_t h, uint32_t& secInfo, uint32_t& lo, uint32_t& hi)
{
    if ((h & 3) || !InRam(h, 0x58)) return false;
    uint32_t n = Read32(h + 0x08);
    if (n == 0 || n >= 64 || Read32(h + 0x0C) != h + 0x58 || Read32(h + 0x18) != 1) return false;
    uint32_t code = Read8(h + 0x20);
    if (code >= n) return false;
    secInfo = h + 0x58;
    lo = Read32(secInfo + 8 * code);
    uint32_t size = Read32(secInfo + 8 * code + 4);
    if (size == 0 || (lo & 3) || lo < secInfo + 8 * n || lo - h > 0x1000 || !InRam(lo, size)) return false;
    hi = lo + size;
    return true;
}

// Still the module that was found there (its header and code range unchanged)
static bool RsoStillThere(const RsoActive& a)
{
    uint32_t si, lo, hi;
    return a.headerless || (RsoHeaderAt(a.header, si, lo, hi) && si == a.secInfo && lo == a.lo && hi == a.hi);
}

// Which recompiled module (if any) the code of a is: compared by the masked hash with each of
// its size. A module that is already in use somewhere else isn't taken twice (one
// g_ppcModDelta entry per module).
static void RsoCompare(RsoActive& a)
{
    a.recheck = false;
    RelModule* was = a.mod;
    a.mod = nullptr;
    s_modGen++;
    bool sized = false;
    for (RelModule* rm : s_rsoMods)
    {
        const PPCRelModule& c = *rm->code;
        if (c.textEnd - c.textBegin != a.hi - a.lo || RelInterpretAnyway(c.name)) continue;
        sized = true;
        if (!RelModuleMatches(*rm, a.lo)) continue;
        bool elsewhere = false;
        for (const RsoActive& o : s_rsoActive)
            if (&o != &a && o.mod == rm && o.lo != a.lo && RsoStillThere(o)) elsewhere = true;
        if (elsewhere)
        {
            LOG_INFO(".rso module {} at {:08x} is also linked elsewhere: interpreting this copy", c.name, a.lo);
            continue;
        }
        a.mod = rm;
        uint32_t delta = a.lo - c.textBegin;
        if (g_ppcModDelta[c.deltaIndex] != delta || was != rm)
        {
            g_ppcModDelta[c.deltaIndex] = delta;
            LOG_INFO(".rso module {} is linked at {:08x} (header {:08x}): using its recompiled code", c.name, a.lo, a.header);
        }
        return;
    }
    static std::unordered_set<uint64_t> told;   // (header, code size): said once
    if (!told.insert(((uint64_t)a.header << 32) | (a.hi - a.lo)).second) return;
    if (!sized)
    {
        LOG_INFO(".rso module at {:08x} (header {:08x}, {:x} bytes of code) has no recompiled version: interpreting it",
                 a.lo, a.header, a.hi - a.lo);
        return;
    }
    LOG_INFO(".rso module at {:08x} (header {:08x}) differs from the recompiled ones of its size: interpreting it", a.lo, a.header);
    // RECOMP_DUMP_MISMATCH=1: its code as it is in memory (tools: compare with relmods/<name>/image.bin)
    if (getenv("RECOMP_DUMP_MISMATCH"))
        if (FILE* f = fopen(std::format("mismatch_rso_{:08x}.bin", a.lo).c_str(), "wb"))
        {
            fwrite(g_base + a.lo, 1, a.hi - a.lo, f);
            fclose(f);
        }
}

// A header found at h (code [lo, hi)): kept, replacing what was found there before; compared
// now if it is new or changed since
static void RsoAdd(uint32_t h, uint32_t secInfo, uint32_t lo, uint32_t hi)
{
    for (size_t i = 0; i < s_rsoActive.size();)
    {
        RsoActive& o = s_rsoActive[i];
        if (o.header == h && o.lo == lo && o.hi == hi) return;   // known (its writes marked it to compare again)
        if (o.lo < hi && lo < o.hi) s_rsoActive.erase(s_rsoActive.begin() + i);   // what was there before
        else i++;
    }
    s_modGen++;
    RsoActive a{ h, secInfo, lo, hi, nullptr };
    s_rsoActive.push_back(a);
    RsoCompare(s_rsoActive.back());
}

// Looks for linked .rso headers whose code reaches into the blocks invalidated since the last
// look: from s_rsoReach before each block (a header comes before its code) to its end.
static void RsoScanDirty()
{
    std::vector<uint32_t> blocks(s_rsoDirty.begin(), s_rsoDirty.end());
    s_rsoDirty.clear();
    std::sort(blocks.begin(), blocks.end());
    uint32_t done = 0;   // scanned up to here (blocks are sorted: overlapping windows once)
    for (uint32_t b : blocks)
    {
        uint32_t lo = b << 16, hi = lo + 0x10000;
        uint32_t from = std::max(lo >= s_rsoReach ? lo - s_rsoReach : 0u, done);
        // (within the memory the block is in)
        uint32_t ram = lo >= 0x90000000 ? 0x90000000u : 0x80000000u;
        uint32_t ramEnd = ram + (ram == 0x90000000u ? MEM2_SIZE : MEM1_SIZE);
        if (lo < ram || lo >= ramEnd) continue;
        from = std::max(from, ram);
        hi = std::min(hi, ramEnd - 0x60);
        for (uint32_t h = from & ~3u; h < hi; h += 4)
        {
            uint32_t si, clo, chi;
            if (Read32(h + 0x0C) != h + 0x58) continue;   // (the cheap test first)
            if (RsoHeaderAt(h, si, clo, chi) && clo < hi && lo < chi) RsoAdd(h, si, clo, chi);
        }
        done = std::max(done, hi);
    }
}

// Code at addr that no module found so far covers, called while nothing was invalidated (a
// game whose RSO linker invalidates its code another way, e.g. all at once): looked back from
// it once for a header whose code covers it. Each address once, and at most a few thousand
// (code that is no module's, run in the interpreter, would otherwise be looked at again and again).
static void RsoProbe(uint32_t addr)
{
    if (s_rsoProbed.size() >= 4096 || !s_rsoProbed.insert(addr).second) return;
    uint32_t ram = addr >= 0x90000000 ? 0x90000000u : 0x80000000u;
    uint32_t stop = addr - ram > s_rsoReach ? addr - s_rsoReach : ram;
    for (uint32_t h = addr & ~3u; h >= stop && h >= 4; h -= 4)
    {
        uint32_t si, lo, hi;
        if (Read32(h + 0x0C) != h + 0x58) continue;
        if (RsoHeaderAt(h, si, lo, hi) && addr >= lo && addr < hi)
        {
            RsoAdd(h, si, lo, hi);
            return;
        }
    }
}

// The recompiled function at addr in a linked .rso module, or nullptr
static PPCFunc RsoLookup(uint32_t addr)
{
    if (!s_rsoDirty.empty()) RsoScanDirty();
    for (int pass = 0; pass < 2; pass++)
    {
        for (size_t i = 0; i < s_rsoActive.size(); i++)
        {
            RsoActive& a = s_rsoActive[i];
            if (addr < a.lo || addr >= a.hi) continue;
            if (!RsoStillThere(a))
            {
                s_modGen++;   // (kept without its header, or forgotten)
                // its header changed: a game that frees the header once the module is linked
                // still runs the code, which is kept while it is the same (compared now, and
                // again whenever relocations are written into it); otherwise the module was
                // unloaded (its memory reused) and is forgotten (a module linked there since
                // was found by RsoScanDirty already)
                if (a.mod && RelModuleMatches(*a.mod, a.lo))
                {
                    a.headerless = true;
                    LOG_INFO(".rso module {} at {:08x}: its header is gone, its code is still there: kept", a.mod->code->name, a.lo);
                }
                else
                {
                    s_rsoActive.erase(s_rsoActive.begin() + i);
                    break;
                }
            }
            if (a.recheck) RsoCompare(a);
            if (a.headerless && !a.mod)
            {
                s_modGen++;
                s_rsoActive.erase(s_rsoActive.begin() + i);   // (not that module any more)
                break;
            }
            return a.mod ? a.mod->table[(addr - a.lo) / 4] : nullptr;
        }
        // not in a module found so far: main.dol's code isn't looked for in modules
        if (pass || Discovered_InMainCode(addr) || !InRam(addr, 4)) return nullptr;
        RsoProbe(addr);
    }
    return nullptr;
}

// ppc_icbi on a line outside main.dol's code: a module found there is compared again on its
// next use (relocations written into it: another module linked against it, it was compared
// before its linker was done, or another module was linked over it), and the block is looked
// at for new headers.
static void RsoNoteInvalidate(uint32_t line)
{
    line = (line & 0x1FFFFFFF) | 0x80000000;   // (an uncached or physical address: the cached one)
    if (!InRam(line, 32)) return;
    for (RsoActive& a : s_rsoActive)
        if (line + 32 > a.lo && line < a.hi) a.recheck = true;
    s_rsoDirty.insert(line >> 16);
}

// addr is in the code of a module the game linked (one the build recompiled, whose code
// differs here: the interpreter runs it)
static bool InLinkedModule(uint32_t addr)
{
    for (const RelActive& a : s_relActive)
        if (addr >= a.lo && addr < a.hi && !a.mod) return true;
    for (const RsoActive& a : s_rsoActive)
        if (addr >= a.lo && addr < a.hi && !a.mod) return true;
    return false;
}

// ---- code the game patches while playing (a plugin loader such as Syringe writes a branch
// to its hook into main.dol's or a module's code, then invalidates the instruction cache).
// The recompiled code can't see such a write: icbi tells us where to look.
static std::vector<std::pair<uint32_t, std::vector<uint8_t>>> s_origText;   // main.dol's code as built
static std::unordered_set<uint32_t> s_patchNoted;
// main.dol's word at a as built (0 outside its code)
static uint32_t OriginalAt(uint32_t a)
{
    // (the end is checked as a distance: a + 4 would wrap around at the top of the 32-bit
    // space, as for lr - 4 with lr = 0, and read far outside the copy: Angry Birds Trilogy)
    for (auto& [s, d] : s_origText)
        if (a >= s && (uint64_t)(a - s) + 4 <= d.size())
        {
            const uint8_t* p = d.data() + (a - s);
            return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
        }
    return 0;
}

// a bl (not b / ba / bla): its target, else 0
static uint32_t BlTarget(uint32_t at, uint32_t w)
{
    if ((w >> 26) != 18 || (w & 3) != 1) return 0;
    return at + (uint32_t)(((int32_t)(w << 6)) >> 6 & ~3);
}

// ---- Continuations: a longjmp-like jump (a game's own context switch: Star Wars: The Clone
// Wars lands on 800064D0) goes on in the middle of a function, right after a call, with the LR
// that function saved. It isn't a function start, so the recompiled code had no entry there and
// the interpreter ran it, and then, frame by frame, every caller above it for the rest of the
// game (nothing returned to recompiled code any more). The build now compiles a continuation for
// each such return point the game was seen to reach (noted "return" in recomp_discovered.txt):
// the function's code entered at that place. Cpu_RunFromReturnPoint runs it, then the caller's
// continuation where it returns to, and so on up the call chain, each frame recompiled where
// the build has it and interpreted (and noted for the next build) where it doesn't.
static std::unordered_map<uint64_t, PPCFunc> s_conts;   // by release << 32 | address
void Cpu_SetContinuations(const PPCContinuation* list)
{
    s_conts.clear();
    // (RECOMP_NO_CONTINUATIONS=1, a test aid: the build's are left out, so every return point
    // goes the way of one the build doesn't have: compiled while playing, hot_code.h)
    static const bool none = getenv("RECOMP_NO_CONTINUATIONS") != nullptr;
    if (none) list = nullptr;
    for (; list && list->fn; list++) s_conts[(uint64_t)list->release << 32 | list->addr] = list->fn;
    if (!s_conts.empty()) LOG_INFO("game code: {} continuations (return points reached by longjmp-like jumps)", s_conts.size());
}

static uint32_t BlTarget(uint32_t at, uint32_t w);
static uint32_t OriginalAt(uint32_t a);
static bool InRunningProgram(uint32_t addr);
void Interp_RunRest(PPCContext& ctx, uint8_t* base, uint32_t addr, uint32_t ret);
extern "C" void Interp_Run(PPCContext& ctx, uint8_t* base, uint32_t entry);
static void NativeMiss(uint32_t addr, uint32_t lr, bool module);

// A word of the code of a recompiled module linked at a now (cpu.h Cpu_ModuleAt), as the CPU
// runs it: that code was checked against the build's, and its linker-filled words (a bl's
// target among them) hold where the game linked things. 0 where no recompiled module's code is.
static uint32_t ModuleWordAt(uint32_t a)
{
    const char* mod = nullptr;
    uint32_t at = 0;
    return Cpu_ModuleAt(a, &mod, &at) ? Read32(a) : 0;
}

// Cpu_IsReturnPoint for an address in a recompiled module's code: right after a bl, and lr
// comes after a bl to somewhere else (in main.dol's code as built, or in a recompiled module's).
// main.dol's own return points stay Cpu_IsReturnPoint's (main.dol's words only, as before).
static bool ModuleReturnPoint(uint32_t addr, uint32_t lr)
{
    if (!BlTarget(addr - 4, ModuleWordAt(addr - 4))) return false;
    uint32_t w = OriginalAt(lr - 4);
    if (!w) w = ModuleWordAt(lr - 4);
    const uint32_t caller = BlTarget(lr - 4, w);
    return caller != 0 && caller != addr;
}

static void Cpu_RunFromReturnPoint(PPCContext& ctx, uint8_t* base, uint32_t addr)
{
    constexpr uint32_t kChainEnd = 0xFFFFFFFCu;   // (the interpreter's stop: never a real address)
    for (;;)
    {
        const char* mod = nullptr;
        uint32_t at = 0;
        // A recompiled module's code (Cpu_ModuleAt: the module linked there now, whose code is
        // the recompiled one; never main.dol's, which goes on as before): the rest of its function
        // compiled while playing (hot_code.h HotCode_FindModule: entered at that place, as a
        // continuation is; the build makes no continuations for modules), the fully native mode
        // waiting for it; the interpreter runs it until then. Not noted for the build: a return
        // point made a module's function start would return to the jump, not to the saved lr.
        if (!InRunningProgram(addr) && Cpu_ModuleAt(addr, &mod, &at))
        {
            if (PPCFunc piece = HotCode_FindModule(mod, at, g_config.fullyNative))
                piece(ctx, base);
            else
            {
                static std::unordered_set<uint32_t> told;
                if (told.insert(addr).second)
                    LOG_INFO("return point {:08x} in module {} (lr={:08x}) has no piece yet: interpreted", addr, mod, ctx.lr);
                NativeMiss(addr, ctx.lr, true);
                Interp_RunRest(ctx, base, addr, kChainEnd);   // until the function returns, frame gone
            }
        }
        else
        {
            auto it = s_conts.find((uint64_t)g_ppcRelease << 32 | addr);
            PPCFunc hot = nullptr;
            if (it != s_conts.end())
                it->second(ctx, base);   // the rest of the function, recompiled
            // none in the build: compiled now (hot_code.h; the fully native mode waits for it), the
            // interpreter runs it until then; noted for the next build either way
            else if (Discovered_Note(addr, ctx.lr, DiscoveredKind::Main), (hot = HotCode_Find(addr, g_config.fullyNative)))
                hot(ctx, base);
            else
            {
                static std::unordered_map<uint32_t, int> seen;
                if (seen[addr]++ == 0) LOG_INFO("return point {:08x} (lr={:08x}) has no continuation yet: interpreted", addr, ctx.lr);
                NativeMiss(addr, ctx.lr, false);
                Interp_RunRest(ctx, base, addr, kChainEnd);   // until the function returns, frame gone
            }
        }
        // where that function returns to: its epilogue put its caller's return address in LR
        uint32_t next = ctx.lr;
        if (ppc_lookup(next))
        {
            ppc_call_indirect(ctx, base, next);   // a function start (a thread's exit routine)
            return;
        }
        if (!InRunningProgram(next) || !BlTarget(next - 4, OriginalAt(next - 4)))
        {
            // a return into a recompiled module's code right after a bl (a module's function
            // called the one that returned): that module's return point, the same way (the
            // interpreter ran the rest of its caller before, whatever the module)
            if (!InRunningProgram(next) && BlTarget(next - 4, ModuleWordAt(next - 4)))
            {
                addr = next;
                continue;
            }
            Interp_Run(ctx, base, next);   // not a return point of main.dol or a module: as before
            return;
        }
        addr = next;
    }
}

bool Cpu_IsReturnPoint(uint32_t addr, uint32_t lr)
{
    // right after a bl, and the code that came here was a bl to somewhere else (not an
    // indirect call: a constructor table's blrl calls real function starts that can follow
    // a function ending in a bl)
    if (!BlTarget(addr - 4, OriginalAt(addr - 4))) return false;
    uint32_t caller = BlTarget(lr - 4, OriginalAt(lr - 4));
    return caller != 0 && caller != addr;
}

void Cpu_SetOriginalCode(uint32_t addr, const uint8_t* data, uint32_t size)
{
    s_origText.push_back({ addr, std::vector<uint8_t>(data, data + size) });
}

// The code a game runs from its virtual memory, as built (Rogue Squadron II/III: the program
// inside main.dol, boot.cpp): its pages are never in guest memory here (the game's pager brings
// them in on instruction faults, which recompiled code doesn't take), so this is where reads of
// that code look (Cpu_VirtualCode32)
static std::vector<std::pair<uint32_t, std::vector<uint8_t>>> s_virtText;

void Cpu_SetVirtualCode(uint32_t addr, const uint8_t* data, uint32_t size)
{
    s_virtText.push_back({ addr, std::vector<uint8_t>(data, data + size) });
}

bool Cpu_VirtualCode32(uint32_t addr, uint32_t& word)
{
    for (const auto& [at, bytes] : s_virtText)
        if (addr >= at && (uint64_t)addr + 4 <= (uint64_t)at + bytes.size())
        {
            const uint8_t* p = bytes.data() + (addr - at);
            word = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
            return true;
        }
    return false;
}

// ---- another program in main.dol's place. A disc can hold more than one program: Zelda:
// Collector's Edition's menu loads an exec loader (execD.img) that reads a game's DOL out of
// a .tgc file over the menu's own code and jumps to it. main.dol's recompiled functions
// must not run for that code: once the instruction cache is invalidated (the loader and the
// OS do that after loading code), main.dol's code in memory is compared with the build's,
// a sample of its words; when most differ, another program is there and code in main.dol's
// range is interpreted, until main.dol's own code is back.
// Such programs can be recompiled too (a recipe's "executables", tools/regions.py
// Executable): then the one found in memory is switched to, its code running recompiled
// like main.dol's. Only a program none of the builds matches is interpreted.
static bool s_mainCheck = false;      // check main.dol's code on the next lookup
static bool s_mainReplaced = false;   // a program no build matches is in its place

using CodeText = std::vector<std::pair<uint32_t, std::vector<uint8_t>>>;   // (address, bytes) per text section

// A program that can be in main.dol's place: its code and its text as built. s_origText is
// the running program's text (swapped in and out with the image's own copy).
struct ExecImage
{
    const PPCRegionCode* code;
    CodeText text;
    bool loaded = false;   // its text was read from the disc (main.dol's: at boot)
};
static std::vector<ExecImage> s_images;   // [0] main.dol, then the executables
static size_t s_activeImage = 0;
int g_programSlot = 0;   // (game_addrs.h: s_activeImage, which program the native layers are about)

void Threads_ProgramSwitched();   // kernel/threads.cpp
void GX_ResetGatherPipe();        // gx/gx_fifo.cpp: WPAR written (mtspr 921)
void EFB_Write32(uint32_t ea, uint32_t v);   // gx/renderer.cpp: an EFB poke (locked-cache DMA into the EFB)

// A program file's code: the text sections of a .dol, of the DOL inside a .tgc (magic
// AE0F38A2, the DOL at the offset in the header's word 0x1C) or of an .elf's executable
// loadable segments (as tools/tgc.py turns one into a DOL); empty if the file isn't one.
// (Only the start of the file is read for a .tgc: they run to hundreds of MB.)
static CodeText ReadProgramText(const std::filesystem::path& path)
{
    CodeText text;
    FILE* fp = fopen(path.string().c_str(), "rb");
    if (!fp) return text;
    auto readAt = [&](uint64_t off, size_t n) {
        std::vector<uint8_t> b(n);
        _fseeki64(fp, (int64_t)off, SEEK_SET);
        b.resize(fread(b.data(), 1, n, fp));
        return b;
    };
    auto be = [](const std::vector<uint8_t>& b, size_t o, int n) {
        uint32_t v = 0;
        for (int i = 0; i < n; i++) v = v << 8 | (o + i < b.size() ? b[o + i] : 0);
        return v;
    };
    auto inRam = [](uint32_t a, uint32_t s) {
        return (a >= 0x80000000 && a + (uint64_t)s <= 0x81800000) || (a >= 0x90000000 && a + (uint64_t)s <= 0x94000000);
    };
    std::vector<uint8_t> head = readAt(0, 0x100);
    if (be(head, 0, 4) == 0x7F454C46)   // "\x7fELF": PT_LOAD segments with PF_X
    {
        uint32_t phoff = be(head, 0x1C, 4), phentsize = be(head, 0x2A, 2), phnum = be(head, 0x2C, 2);
        std::vector<uint8_t> ph = readAt(phoff, (size_t)phentsize * phnum);
        for (uint32_t i = 0; i < phnum; i++)
        {
            size_t o = (size_t)i * phentsize;
            uint32_t type = be(ph, o, 4), off = be(ph, o + 4, 4), vaddr = be(ph, o + 8, 4), filesz = be(ph, o + 16, 4),
                     flags = be(ph, o + 24, 4);
            if (type == 1 && (flags & 1) && filesz && inRam(vaddr, filesz)) text.push_back({ vaddr, readAt(off, filesz) });
        }
    }
    else
    {
        uint64_t dol = be(head, 0, 4) == 0xAE0F38A2 ? be(head, 0x1C, 4) : 0;   // a TGC's DOL
        if (dol) head = readAt(dol, 0x100);
        for (int i = 0; i < 7; i++)   // the text sections
        {
            uint32_t off = be(head, i * 4, 4), addr = be(head, 0x48 + i * 4, 4), size = be(head, 0x90 + i * 4, 4);
            if (!size) continue;
            if (off < 0x100 || !inRam(addr, size)) { text.clear(); break; }   // not a DOL
            text.push_back({ addr, readAt(dol + off, size) });
            if (text.back().second.size() != size) { text.clear(); break; }   // cut off
        }
    }
    fclose(fp);
    return text;
}

// The executable's text sections from its file on the disc. Its name is what follows "~"
// in the code's game ID (tools/regions.py exec_name): a path under files/ ('+' for '/') when
// it has a '+' or '.', else a file name without the extension (.tgc, .dol or .elf).
static void LoadExecText(ExecImage& im)
{
    im.loaded = true;
    namespace fs = std::filesystem;
    std::string id = im.code->gameId, name = id.substr(id.find('~') + 1);
    fs::path files = fs::path(Disc_DataDir()) / "files", found;
    std::error_code ec;
    if (name.find_first_of("+.") != std::string::npos)
    {
        std::string rel = name;
        std::replace(rel.begin(), rel.end(), '+', '/');
        if (fs::is_regular_file(files / rel, ec)) found = files / rel;
    }
    else
        for (auto it = fs::recursive_directory_iterator(files, ec); it != fs::recursive_directory_iterator() && !ec; it.increment(ec))
        {
            std::string stem = it->path().stem().string(), ext = it->path().extension().string();
            for (char& c : ext) c = (char)tolower((unsigned char)c);
            if (stem == name && (ext == ".tgc" || ext == ".dol" || ext == ".elf")) { found = it->path(); break; }
        }
    if (found.empty()) { LOG_WARN("recompiled program {}: its file isn't on the disc", name); return; }
    im.text = ReadProgramText(found);
    LOG_INFO("recompiled program {}: {} text sections from {}", name, im.text.size(), found.filename().string());
}

// sampled words of the text that differ from memory, of how many
static std::pair<uint32_t, uint32_t> TextDiffers(const CodeText& text)
{
    uint32_t sampled = 0, differ = 0;
    for (auto& [s, d] : text)
        for (uint32_t off = 0; off + 4 <= d.size(); off += 64)
        {
            const uint8_t* p = d.data() + off;
            sampled++;
            if (ld32n(g_base, s + off) != ((uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3])) differ++;
        }
    return { differ, sampled };
}

static void UseCodeTable(const PPCRegionCode& code);
static void UseModules(const PPCRegionCode& code);

// A program none of the builds matches is in main.dol's place: find which disc file it came
// from (one of the files read last whose code is what memory holds) and note it in the
// install's recomp_executables.txt, so the next build recompiles it too (tools/regions.py
// found_programs; it already takes every .dol/.tgc/.elf, so this catches programs kept
// under other names). Interpreted until then.
static void NoteUnknownProgram()
{
    namespace fs = std::filesystem;
    static std::unordered_set<std::string> checked;   // files that aren't programs, or were noted
    static std::unordered_map<std::string, CodeText> texts;   // programs' code, read once
    if (Disc_DataDir().empty()) return;
    for (const fs::path& f : Disc_RecentFiles())
    {
        std::string key = f.string();
        if (checked.count(key)) continue;
        auto t = texts.find(key);
        if (t == texts.end()) t = texts.emplace(key, ReadProgramText(f)).first;
        const CodeText& text = t->second;
        if (text.empty()) { checked.insert(key); texts.erase(t); continue; }
        auto [d, n] = TextDiffers(text);
        if (!n || d * 16 > n) continue;   // (not this one, or not loaded whole yet)
        checked.insert(key);
        std::error_code ec;
        std::string rel = fs::relative(f, Disc_DataDir(), ec).generic_string();
        if (ec || rel.empty() || rel.starts_with("..")) return;
        fs::path list = fs::path(Disc_DataDir()) / "recomp_executables.txt";
        std::string have;
        if (FILE* in = fopen(list.string().c_str(), "rb"))
        {
            char buf[4096];
            size_t got;
            while ((got = fread(buf, 1, sizeof(buf), in)) > 0) have.append(buf, got);
            fclose(in);
        }
        if (have.find(rel + "\n") == std::string::npos)
            if (FILE* out = fopen(list.string().c_str(), "ab"))
            {
                if (have.empty()) fputs("# Programs the game ran in main.dol's place; the next build recompiles them\n", out);
                fprintf(out, "%s\n", rel.c_str());
                fclose(out);
            }
        LOG_WARN("the program in main.dol's place is {} ({} of {} sampled words differ), which this build didn't "
                 "recompile: it is interpreted now, and noted for the next build", rel, d, n);
        return;
    }
}

static void CheckMainReplaced()
{
    auto [differ, sampled] = TextDiffers(s_origText);
    bool replaced = sampled && differ * 2 > sampled;
    if (replaced && s_images.size() > 1)
    {
        // another recompiled program? It is the one whose text is all there (a few words may
        // differ: code the program patches itself). A program still being loaded matches
        // none yet: checked again when the loader invalidates the cache for the rest.
        for (size_t i = 0; i < s_images.size(); i++)
        {
            if (i == s_activeImage) continue;
            ExecImage& im = s_images[i];
            if (!im.loaded) LoadExecText(im);
            auto [d, n] = TextDiffers(im.text);
            if (!n || d * 16 > n) continue;
            std::swap(s_origText, s_images[s_activeImage].text);   // the old program's text back to its image
            std::swap(s_origText, im.text);
            s_activeImage = i;
            g_programSlot = (int)i;   // (game_addrs.h)
            Region_UseCode(*im.code);
            UseCodeTable(*im.code);
            UseModules(*im.code);
            s_patchNoted.clear();
            Threads_ProgramSwitched();
            void WPAD_ProgramSwitched(); WPAD_ProgramSwitched();   // (input/wpad_hle.cpp: the old program's callbacks)
            // (the native files' own state about the old program's code: game_addrs.h ON_PROGRAM_SWITCH,
            // and their override bodies' statics: PROGRAM_STATICS)
            for (const ProgramSwitchHook* h = ProgramSwitchHook::s_last; h; h = h->next) h->fn();
            ProgramStatic::ResetAll();
            LOG_INFO("program in main.dol's place: {} ({} of {} sampled words differ); its recompiled code runs",
                     im.code->gameId, d, n);
            if (s_mainReplaced) LOG_INFO("(no longer interpreted)");
            s_mainReplaced = false;
            return;
        }
    }
    if (replaced) NoteUnknownProgram();
    if (replaced && !s_mainReplaced)
        LOG_INFO("another program is in main.dol's place ({} of {} sampled words differ): its code is interpreted", differ, sampled);
    else if (!replaced && s_mainReplaced)
        LOG_INFO("{}'s own code is back ({} of {} sampled words differ): its recompiled code runs again",
                 s_images.empty() ? "main.dol" : s_images[s_activeImage].code->gameId, differ, sampled);
    s_mainReplaced = replaced;
}

// (interpreted, or another recompiled program running)
bool Cpu_MainReplaced() { return s_mainReplaced || s_activeImage != 0; }

// The address is in the code of the recompiled program in main.dol's place: main.dol's text
// sections for its own (as before: Discovered_InMainCode), another program's from its file
// (s_origText, swapped in by CheckMainReplaced). A program no build matches has none: its code
// is the interpreter's, never a piece compiled from a build (hot_code.h)
static bool InRunningProgram(uint32_t addr)
{
    if (s_mainReplaced) return false;
    if (s_activeImage == 0) return Discovered_InMainCode(addr);
    for (auto& [s, d] : s_origText)
        if (addr >= s && (uint64_t)(addr - s) < d.size()) return true;
    return false;
}

// Code the game loaded its own way at addr (not the code of the recompiled program running,
// main.dol or another of the disc's, and not a linked module's): its piece (hot_code.h
// HotCode_FindLoaded; the fully native mode waits for one to compile), or null. While main.dol
// runs, any such code gets a piece; while another recompiled program of the disc is in its
// place, only the disc's own code the build made pieces of (HotCode_FindLoadedReady: Call of
// Duty 2's levels run the disc's apploader to start the next level), the rest stays with the
// interpreter as before; while a program no build matches is, nothing (all interpreted).
// ready: only a piece that is ready now (GoOnAt)
static PPCFunc LoadedPieceAt(uint8_t* base, uint32_t addr, bool ready = false)
{
    if (s_mainReplaced || InRunningProgram(addr) || InLinkedModule(addr)) return nullptr;
    if (ready || s_activeImage != 0) return HotCode_FindLoadedReady(base, addr);
    return HotCode_FindLoaded(base, addr, g_config.fullyNative);
}

// The CPU going on at `to` (a jump through lr) until the code comes back to ret, the jumping
// function's return address. A function of the build there runs recompiled, as does loaded code
// with a piece ready (LoadedPieceAt: the stub a disc's apploader copies to 812FFF80 / 8132FF80
// that its functions jump to, which flushes the instruction cache over the apploader in a
// 32768-round loop, then pops their frame and returns to their caller; tools/disc_loader.py
// builds its piece ahead), lr still its own address as it starts, as the blr leaves it. No piece
// is asked for here: such a jump also starts a program just loaded (the SDK's Run()), which must
// stay with the interpreter until the program switch is seen. Anything else, or code that ends
// somewhere else with this stack frame still there, the interpreter runs until ret. One that
// unwound past it (a longjmp-like jump) returns, and the callers' lr checks deal with it as with
// any such jump.
static void GoOnAt(PPCContext& ctx, uint8_t* base, uint32_t to, uint32_t ret)
{
    const uint32_t sp = ctx.r[1];
    PPCFunc f = ppc_lookup(to);
    if (!f) f = LoadedPieceAt(base, to, true);
    if (!f)
    {
        Interp_RunRest(ctx, base, to, ret);
        return;
    }
    f(ctx, base);
    if (ctx.lr != ret && ctx.r[1] <= sp) [[unlikely]]
        Interp_RunRest(ctx, base, ctx.lr, ret);
}

// A patch site this build checks already (PPCRegionCode::patchSites): "<address>" for
// main.dol, "<module> <stand-in address>" for a module
static bool CompiledPatchSite(const std::string& key)
{
    static const std::unordered_set<std::string> sites = [] {
        std::unordered_set<std::string> s;
        const char* p = Region_Code().patchSites;
        std::string all = p ? p : "", line;
        for (size_t i = 0; i <= all.size(); i++)
            if (i == all.size() || all[i] == '\n') { if (!line.empty()) s.insert(line); line.clear(); }
            else line += all[i];
        return s;
    }();
    return sites.count(key) != 0;
}

static const uint8_t* OriginalWord(uint32_t a)
{
    // (the end is checked as a distance: a + 4 would wrap around at the top of the 32-bit
    // space, as for lr - 4 with lr = 0, and read far outside the copy: Angry Birds Trilogy)
    for (auto& [s, d] : s_origText)
        if (a >= s && (uint64_t)(a - s) + 4 <= d.size()) return d.data() + (a - s);
    return nullptr;
}

extern "C" void ppc_icbi(uint8_t* base, uint32_t ea)
{
    uint32_t line = ea & ~31u;
    Interp_ICacheInvalidate(line);   // the interpreter's copy of the line (interpreter.cpp)
    if (OriginalAt(line)) s_mainCheck = true;   // main.dol's code may have been replaced
    // (another recompiled program's code may be loaded where the running one has none)
    else if (s_images.size() > 1 && line >= CODE_BEGIN && line < s_codeEnd) s_mainCheck = true;
    // main.dol: a word that is now a branch somewhere the build didn't put one. Only
    // branches: that's what hooks write, and the code engine's own writes (compiled in
    // already) aren't mistaken for one
    if (OriginalWord(line))
    {
        for (uint32_t a = line; a < line + 32; a += 4)
        {
            const uint8_t* o = OriginalWord(a);
            uint32_t now = ld32n(base, a);
            if (!o || now == ((uint32_t)o[0] << 24 | o[1] << 16 | o[2] << 8 | o[3]) || now >> 26 != 18) continue;
            if (s_patchNoted.insert(a).second)
            {
                bool compiled = CompiledPatchSite(std::format("{:08x}", a));
                LOG_INFO("main.dol code at {:08x} was patched while playing ({:08x}){}", a, now,
                         compiled ? ": the recompiled code checks it" : "");
                if (!compiled)
                {
                    Discovered_NotePatch(a, now, nullptr);
                    // The recompiled function that holds it still runs the old instruction
                    // (the build that compiles the site in is the next one). Calls that look it
                    // up (indirect calls, an rfi) go to the interpreter from here on, which
                    // reads the patched word. Call of Duty 2 patches its DSI handler's call to
                    // its page-in routine (8021169C, in 80211624, which its vector reaches by
                    // rfi): run recompiled, the handler mapped nothing, and the first game
                    // session on a new install stopped at its first page fault.
                    // (the nearest function start before it; one already taken out for an
                    // earlier patch is that function, not a reason to look further back)
                    static std::unordered_set<uint32_t> s_unlisted;
                    for (uint32_t f = a, n = 0; f >= CODE_BEGIN && n < 0x4000; f -= 4, n++)
                    {
                        if (s_unlisted.count(f)) break;
                        size_t i = (f - CODE_BEGIN) / 4;
                        if (i < s_table.size() && s_table[i])
                        {
                            LOG_INFO("recompiled function {:08x} has a patched word at {:08x}: interpreted from now on", f, a);
                            s_table[i] = nullptr;
                            s_unlisted.insert(f);
                            break;
                        }
                    }
                }
            }
        }
        return;
    }
    // a module: checked again on its next use (only marked here: a whole module's range is
    // invalidated line by line when it's linked). Recompiled: a hook may be new; not
    // matching: it may have been compared while the game was still linking it (its linked
    // values not in yet), and the linker invalidates it when done
    for (RelActive& a : s_relActive)
        if (line + 32 > a.lo && line < a.hi)
        {
            a.recheck = true;
            return;
        }
    // a .rso module's code (compared again), or where one may have just been linked
    if (!s_rsoMods.empty()) RsoNoteInvalidate(line);
}

// A module marked by ppc_icbi: looked at again for hooks the build doesn't check; false if
// it has some (it is interpreted from here on). Not its hash: a code list's data writes
// into its code (Project+ keeps data there; not code the module runs) change that too.
static bool RelRecheck(RelActive& a)
{
    a.recheck = false;
    if (NoteModuleHooks(*a.mod, a.lo) == 0) return true;
    s_relChecked[RelKey(a.id, a.lo, a.mod)] = false;
    s_modGen++;
    LOG_INFO("module {} (id {}) at {:08x} was patched while playing: interpreting it", a.mod->code->name, a.id, a.lo);
    a.mod = nullptr;
    return false;
}

// A patch site of the recompiled code (tools/recomp.py patch_sites) found its instruction
// changed: the interpreter runs it and whatever it branches to until the code returns to
// the next instruction (a hook's trampoline branches back there), or returns for the
// function to ret (a hook that replaces the rest of it: Project+'s AsyncRSP does that)
extern "C" bool ppc_patch_site(PPCContext& ctx, uint8_t* base, uint32_t addr, uint32_t ret)
{
    // RECOMP_PATCH_LOG=1: each patch run (where, how it ended), for debugging a plugin's hooks
    static const bool log = getenv("RECOMP_PATCH_LOG") != nullptr;
    // RECOMP_WATCH=<address>: with it, the word there each time (when a game's data goes wrong)
    static const uint32_t watch = getenv("RECOMP_WATCH") ? (uint32_t)strtoul(getenv("RECOMP_WATCH"), nullptr, 16) : 0;
    if (log) LOG_INFO("patch {:08x} (word {:08x}, lr {:08x}, ret {:08x}, r1 {:08x}, r3 {:08x}){}", addr, Read32(addr), ctx.lr, ret,
                      ctx.r[1], ctx.r[3], watch ? std::format(" [{:08x}] = {:08x}", watch, Read32(watch)) : std::string());
    // A patch that is a call (bl) to a recompiled function (what a game's own patcher writes: Call
    // of Duty 2's three at 8021158c-8021169c) runs that function recompiled instead of the
    // interpreter running the whole call, and goes on after the patched instruction, as on the
    // console. (Not a plain b: hooks and Gecko C2 codes branch to a trampoline that branches back
    // into the patched function, which the interpreter below hands back to the recompiled code.)
    const uint32_t w = Read32(addr);
    if ((w >> 26) == 18 && (w & 3) == 1 && !log)
    {
        int32_t d = (int32_t)(w & 0x03FFFFFC);
        if (d & 0x02000000) d -= 0x04000000;
        const uint32_t target = addr + (uint32_t)d;
        if (const PPCFunc fn = ppc_lookup(target))
        {
            ctx.lr = addr + 4;
            fn(ctx, base);
            return false;
        }
    }
    bool returned = !Interp_RunPatch(ctx, base, addr, ret);
    if (log) LOG_INFO("patch {:08x} {} (lr {:08x}, r1 {:08x}, r3 {:08x})", addr, returned ? "returned" : "goes on", ctx.lr, ctx.r[1], ctx.r[3]);
    return returned;
}

bool Cpu_ModuleStandIn(uint32_t addr, const char** name, uint32_t* standIn)
{
    for (const RelActive& a : s_relActive)
        if (a.mod && addr >= a.lo && addr < a.hi)
        {
            *name = a.mod->code->name;
            *standIn = a.mod->code->textBegin + (addr - a.lo);
            return true;
        }
    for (const RsoActive& a : s_rsoActive)
        if (a.mod && addr >= a.lo && addr < a.hi)
        {
            *name = a.mod->code->name;
            *standIn = a.mod->code->textBegin + (addr - a.lo);
            return true;
        }
    return false;
}

bool Cpu_ModuleAt(uint32_t addr, const char** name, uint32_t* at)
{
    // the release's one module recompiled at its link address (Black Knight's HOME menu .rso,
    // Zero Gravity's _MAIN.REL, Super Paper Mario's rel.bin: s_rsoTable), once its code in memory
    // is the recompiled image; first, as in ppc_lookup (a code mod's version of it, below, only
    // where it isn't). Its pieces are made from the release's own analysis (hot_entry.py RSO_MODULE).
    if (addr >= s_rsoBegin && addr < s_rsoEnd && RsoVerified())
    {
        *name = kRsoModule;
        *at = addr;   // (it is linked where it was recompiled)
        return true;
    }
    if (addr >= s_modsLo && addr < s_modsHi)
    {
        SwapModuleLookup(addr);   // (works out which module is linked there now)
        for (const SwapModule& m : s_mods)
            if (m.state > 0 && addr >= m.code->textBegin && addr < m.code->textEnd)
            {
                *name = m.code->name;
                *at = addr;   // (it is linked where it was recompiled)
                return true;
            }
        return false;
    }
    return Cpu_ModuleStandIn(addr, name, at);
}

std::string Cpu_NameLabel(const PPCFuncName* names, uint32_t count, uint32_t addr)
{
    if (!names || !count) return "";
    // the last function starting at or before addr (the table is sorted by start)
    uint32_t lo = 0, hi = count;
    while (lo < hi)
    {
        uint32_t mid = (lo + hi) / 2;
        if (names[mid].start <= addr) lo = mid + 1;
        else hi = mid;
    }
    if (!lo) return "";
    const PPCFuncName& f = names[lo - 1];
    if (addr >= f.end) return "";   // past it: a function without a name
    return addr == f.start ? std::string(f.name) : std::format("{}+0x{:x}", f.name, addr - f.start);
}

std::string Cpu_GuestFunctionLabel(uint32_t addr)
{
    if (!Region_Selected()) return "";
    const PPCRegionCode& code = Region_Code();
    // main.dol
    if (addr >= CODE_BEGIN && addr < s_codeEnd)
        if (std::string s = Cpu_NameLabel(code.funcNames, code.funcNameCount, addr); !s.empty()) return s;
    // a module recompiled for any load address, where the game linked it: its names are by
    // the address it was recompiled at (the stand-in address)
    for (const RelActive& a : s_relActive)
        if (a.mod && addr >= a.lo && addr < a.hi)
        {
            const PPCRelModule& m = *a.mod->code;
            uint32_t standIn = m.textBegin + (addr - a.lo);
            std::string s = Cpu_NameLabel(m.names, m.nameCount, standIn);
            return s.empty() ? std::format("{}+0x{:x}", m.name, addr - a.lo) : std::format("{}: {}", m.name, s);
        }
    // (a .rso module the same way)
    for (const RsoActive& a : s_rsoActive)
        if (a.mod && addr >= a.lo && addr < a.hi)
        {
            const PPCRelModule& m = *a.mod->code;
            std::string s = Cpu_NameLabel(m.names, m.nameCount, m.textBegin + (addr - a.lo));
            return s.empty() ? std::format("{}+0x{:x}", m.name, addr - a.lo) : std::format("{}: {}", m.name, s);
        }
    // a module that takes turns at one place: the one whose code is in memory
    for (const SwapModule& sm : s_mods)
        if (sm.state > 0 && addr >= sm.code->textBegin && addr < sm.code->textEnd)
        {
            std::string s = Cpu_NameLabel(sm.code->names, sm.code->nameCount, addr);
            return s.empty() ? std::format("{}+0x{:x}", sm.code->name, addr - sm.code->textBegin)
                             : std::format("{}: {}", sm.code->name, s);
        }
    return "";
}

bool Cpu_IsRecompiledModuleCode(uint32_t addr)
{
    if (s_rel.empty()) return false;
    // a .rso module found so far (one linked moments ago is found by the lookup that runs it)
    for (const RsoActive& a : s_rsoActive)
        if (a.mod && addr >= a.lo && addr < a.hi) return true;
    // the module list is looked at on each write (a short walk): a module linked moments ago
    // is compared before the code engine's first write into it, which would otherwise make
    // it differ (Project+ keeps data in sora_melee's and sora_scene's code)
    uint64_t sig = LinkedModulesSignature();
    if (sig != s_relListSig || s_relPending)
    {
        s_relListSig = sig;
        RelRefresh();
    }
    for (const RelActive& a : s_relActive)
        if (a.mod && addr >= a.lo && addr < a.hi) return true;
    return false;
}

static PPCFunc RelLookup(uint32_t addr)
{
    for (int pass = 0; pass < 2; pass++)
    {
        for (RelActive& a : s_relActive)
        {
            if (addr < a.lo || addr >= a.hi) continue;
            // still that module (its header unchanged): use it
            if (Read32(a.header) == a.id && Read32(a.header + 0x10) == a.secInfo)
            {
                if (a.recheck && !a.mod && s_relById.count(a.id))
                {
                    // compared before the game finished linking it: compare it again
                    LOG_INFO("module id {} at {:08x} changed since it was compared: comparing it again", a.id, a.lo);
                    auto range = s_relById.equal_range(a.id);
                    for (auto it = range.first; it != range.second; ++it) s_relChecked.erase(RelKey(a.id, a.lo, it->second));
                    s_relChecked.erase(((uint64_t)a.id << 32) | 1);
                    RelRefresh();
                    return RelLookup(addr);   // in the new list (a was in the old one)
                }
                if (a.mod && a.recheck && !RelRecheck(a)) return nullptr;
                return a.mod ? a.mod->table[(addr - a.lo) / 4] : nullptr;
            }
            break;
        }
        // not found, or the module there changed: look at the module list again (only when
        // it changed, so code no module covers doesn't walk it every time)
        uint64_t sig = LinkedModulesSignature();
        if (pass || (sig == s_relListSig && !s_relPending)) return nullptr;
        s_relListSig = sig;
        RelRefresh();
    }
    return nullptr;
}

extern "C" void Interp_Run(PPCContext& ctx, uint8_t* base, uint32_t entry);

// The program's functions in main.dol's range (and its linked module's, if it has one)
static void UseCodeTable(const PPCRegionCode& code)
{
    s_rsoBegin = code.rsoTextBegin;
    s_rsoEnd = code.rsoTextEnd;
    // the table reaches past main.dol's highest function (not a module's), within MEM1
    s_codeEnd = CODE_END_MIN;
    for (const PPCFuncMapping* m = code.funcs; m->host; m++)
        if (!(m->guest >= s_rsoBegin && m->guest < s_rsoEnd) && m->guest >= s_codeEnd &&
            m->guest < 0x80000000u + MEM1_SIZE)
            s_codeEnd = m->guest + 4;
    s_table.assign((s_codeEnd - CODE_BEGIN) / 4, nullptr);
    // the virtual-memory code's range (functions below 0x80000000)
    s_virtBegin = s_virtEnd = 0;
    for (const PPCFuncMapping* m = code.funcs; m->host; m++)
        if (m->guest < 0x80000000u)
        {
            s_virtBegin = s_virtEnd ? std::min(s_virtBegin, m->guest) : m->guest;
            s_virtEnd = std::max(s_virtEnd, m->guest + 4);
        }
    s_virtTable.assign((s_virtEnd - s_virtBegin) / 4, nullptr);
    size_t n = 0;
    s_rsoState = 0;
    s_rsoTable.assign((s_rsoEnd - s_rsoBegin) / 4, nullptr);
    for (const PPCFuncMapping* m = code.funcs; m->host; m++, n++)
    {
        if (m->guest >= s_rsoBegin && m->guest < s_rsoEnd)
        {
            s_rsoTable[(m->guest - s_rsoBegin) / 4] = m->host;
            continue;
        }
        // (a modded disc's Gecko code handler at 80001800 is recompiled too, but never runs:
        // tools/stage.py unhooks it)
        if (m->guest < 0x80000000u)
        {
            s_virtTable[(m->guest - s_virtBegin) / 4] = m->host;
            continue;
        }
        if (m->guest < CODE_BEGIN || m->guest >= s_codeEnd) continue;
        s_table[(m->guest - CODE_BEGIN) / 4] = m->host;
    }
    LOG_INFO("registered {} recompiled functions ({})", n, code.gameId);
    if (s_virtEnd)
        LOG_INFO("recompiled code in the game's virtual memory: {:08x}-{:08x}", s_virtBegin, s_virtEnd);
}

// The code modules of the program in main.dol's place (PPCRegionCode::modules, relModules):
// at boot main.dol's, and another program's own when it takes over (a .tgc's modules: the Wind
// Waker demo on Zelda: Collector's Edition), so its modules run recompiled too. What was
// worked out about the modules in memory is the old program's: dropped (the module list is
// looked at again on the next call into module memory).
static void UseModules(const PPCRegionCode& code)
{
    s_relActive.clear();
    s_relChecked.clear();
    s_modGen++;
    s_relListSig = 1;
    s_relPending = false;
    s_modsListSig = 0;
    s_modsLo = s_modsHi = 0;
    s_mods.clear();
    for (uint32_t i = 0; code.modules && i < code.moduleCount; i++)
    {
        SwapModule sm;
        sm.code = &code.modules[i];
        sm.table.assign((sm.code->textEnd - sm.code->textBegin) / 4, nullptr);
        for (const PPCFuncMapping* m = sm.code->funcs; m->host; m++)
            sm.table[(m->guest - sm.code->textBegin) / 4] = m->host;
        s_modsLo = i ? std::min(s_modsLo, sm.code->textBegin) : sm.code->textBegin;
        s_modsHi = std::max(s_modsHi, sm.code->textEnd);
        s_mods.push_back(std::move(sm));
    }
    if (!s_mods.empty())
        LOG_INFO("{} recompiled modules the game links at run time ({:08x}-{:08x})", s_mods.size(), s_modsLo, s_modsHi);
    // modules recompiled for any load address: function tables by stand-in address
    s_rel.clear();
    s_relById.clear();
    s_rel.reserve(code.relModuleCount);
    for (uint32_t i = 0; code.relModules && i < code.relModuleCount; i++)
    {
        RelModule rm;
        rm.code = &code.relModules[i];
        rm.table.assign((rm.code->textEnd - rm.code->textBegin) / 4, nullptr);
        for (const PPCFuncMapping* m = rm.code->funcs; m->host; m++)
            rm.table[(m->guest - rm.code->textBegin) / 4] = m->host;
        s_rel.push_back(std::move(rm));
    }
    // (.rso modules are found by their header, the others by their id in the OS's list)
    s_rsoMods.clear();
    s_rsoActive.clear();
    s_rsoDirty.clear();
    s_rsoProbed.clear();
    s_rsoReach = 0;
    for (RelModule& rm : s_rel)
        if (rm.code->moduleId == PPC_RSO_MODULE_ID)
        {
            s_rsoMods.push_back(&rm);
            // (its code begins within 0x1000 of its header: RsoHeaderAt)
            s_rsoReach = std::max(s_rsoReach, rm.code->textEnd - rm.code->textBegin + 0x1000);
        }
        else
            s_relById.emplace(rm.code->moduleId, &rm);
    if (!s_rel.empty()) LOG_INFO("{} modules recompiled for any load address", s_rel.size());
    if (!s_rsoMods.empty()) LOG_INFO("({} of them .rso modules, found by their header in memory)", s_rsoMods.size());
}

void Cpu_Init()
{
    const PPCRegionCode& code = Region_Code();
    UseCodeTable(code);
    // the programs that can be in main.dol's place: main.dol's own (its text is s_origText,
    // from boot) and the release's other recompiled programs (their text read when needed)
    s_images.clear();
    s_activeImage = 0;
    g_programSlot = 0;
    s_images.push_back({ &code, {}, true });
    for (const PPCRegionCode* e : Region_Executables()) s_images.push_back({ e, {}, false });
    UseModules(code);
    Timebase_Init();
}

void Cpu_SetFunction(uint32_t guest, PPCFunc f)
{
    s_table[(guest - CODE_BEGIN) / 4] = f;
}

uint32_t Cpu_CodeAddr(uint32_t a)
{
    // A game that runs code from its virtual memory (s_virtBegin) returns to addresses there
    // (an exception's return address, an rfi's target): those are kept. Any other address
    // below 0x80000000 is a physical one, which code runs at in the cached mirror.
    bool virt = s_virtEnd && a >= 0x10000000 && a < 0x80000000;
    return virt ? a : a | 0x80000000;
}

extern "C" PPCFunc ppc_lookup(uint32_t addr)
{
    // the release's module; when the code there isn't it, a code mod's version of it may be
    // (tools/stage.py lists modded modules with the ones that take turns, below)
    if (addr >= s_rsoBegin && addr < s_rsoEnd && !(addr & 3) && RsoVerified())
        return s_rsoTable[(addr - s_rsoBegin) / 4];
    if (addr >= s_modsLo && addr < s_modsHi && !(addr & 3))
        return SwapModuleLookup(addr);
    if (addr & 3) return nullptr;
    if (addr - s_virtBegin < s_virtEnd - s_virtBegin) return s_virtTable[(addr - s_virtBegin) / 4];
    if (addr >= CODE_BEGIN && addr < s_codeEnd)
    {
        if (s_mainCheck)
        {
            s_mainCheck = false;
            CheckMainReplaced();
        }
        if (!s_mainReplaced)
            if (PPCFunc f = s_table[(addr - CODE_BEGIN) / 4]) return f;
    }
    // module code (wherever the game linked it): a .rel's (the OS's list), then a .rso's
    // (found by its header)
    if (!s_rel.empty() && addr >= 0x80000000)
    {
        if (PPCFunc f = RelLookup(addr)) return f;
        return s_rsoMods.empty() ? nullptr : RsoLookup(addr);
    }
    return nullptr;
}

// Logs every .rel module the game has linked (the OS's module list, head at 0x800030C8)
// that wasn't logged before: its id, where its header and code sections are and its .bss
// size. Where a game puts each module is what a recipe's module entry needs.
static void LogLinkedModules()
{
    static std::unordered_map<uint64_t, bool> logged;   // (id, header address)
    int guard = 0;
    for (uint32_t m = Read32(0x800030C8); m >= 0x80000000 && m < 0x80000000 + MEM1_SIZE && guard < 64; m = Read32(m + 4), guard++)
    {
        uint32_t id = Read32(m);
        if (logged[((uint64_t)id << 32) | m]) continue;
        logged[((uint64_t)id << 32) | m] = true;
        uint32_t n = Read32(m + 0x0C), info = Read32(m + 0x10);
        std::string secs;
        for (uint32_t i = 0; i < n && i < 32 && info >= 0x80000000; i++)
        {
            uint32_t off = Read32(info + 8 * i), size = Read32(info + 8 * i + 4);
            if (size) secs += std::format(" {}:{:08x}+{:x}{}", i, off & ~1u, size, (off & 1) ? "x" : "");
        }
        LOG_INFO("linked module id {} at {:08x}, bss {:x}, sections{}", id, m, Read32(m + 0x20), secs);
    }
}

// A release whose recipe has no "module" yet (e.g. a disc nobody has added) runs the code
// it links at run time in the interpreter. The first time that happens, save the memory the
// build tools need to recompile it (tools/rel_dump.py for MEM1 .rel modules, tools/rso.py
// for MEM2 .rso modules) to module_dump/<game ID>/ next to the program, with a note the
// launcher shows (ui/launcher.cpp): the next build picks the dump up by itself.
static void SaveModuleDump(uint8_t* base, uint32_t addr)
{
    static bool done = false;
    // (not while another program is in main.dol's place: its modules aren't the release's,
    // and the build doesn't recompile an executable's modules yet)
    if (done || Cpu_MainReplaced()) return;
    done = true;
    namespace fs = std::filesystem;
    fs::path dir = Platform_UserDir() / "module_dump" / Region_Current().gameId;
    std::error_code ec;
    fs::create_directories(dir, ec);
    bool mem2 = addr >= 0x90000000;
    // MEM1 whole (24 MiB); MEM2 the first MiB, where the SDK puts the modules it loads there
    fs::path file = dir / (mem2 ? "mem2_dump.bin" : "mem1_dump.bin");
    if (FILE* f = fopen(file.string().c_str(), "wb"))
    {
        fwrite(base + (mem2 ? 0x90000000u : 0x80000000u), 1, mem2 ? 0x100000 : MEM1_SIZE, f);
        fclose(f);
    }
    if (FILE* f = fopen((dir / "pending.txt").string().c_str(), "w"))
    {
        fprintf(f, "Code this release loads while running (at %08x) isn't recompiled in this build, so it\n"
                   "runs in the slower interpreter. This folder holds what the build needs to fix that:\n"
                   "build the game's code again (the launcher's \"Build it again\"; tools/build_game_code.py)\n"
                   "and it is picked up automatically (this file then becomes included.txt).\n", addr);
        fclose(f);
    }
    LOG_WARN("code loaded at run time ({:08x}) isn't recompiled for this release; saved {} for the next build "
             "(see module_dump/{}/pending.txt)", addr, file.string(), Region_Current().gameId);
}

// A .rel module's size as a file, from its header before it is linked (offsets still relative):
// the end of its furthest section with data, of its import table and of each import's
// relocation list (R_DOLPHIN_END, type 203, closes one). 0 if the header doesn't look right.
static uint32_t RelFileSize(uint32_t m)
{
    uint32_t n = Read32(m + 0x0C), info = Read32(m + 0x10), ver = Read32(m + 0x1C);
    uint32_t imp = Read32(m + 0x28), impSize = Read32(m + 0x2C);
    if (n == 0 || n > 64 || ver < 1 || ver > 3 || info >= 0x01000000 || imp >= 0x01000000 || impSize > 0x10000)
        return 0;
    uint32_t end = info + 8 * n;
    for (uint32_t i = 0; i < n; i++)
    {
        uint32_t off = Read32(m + info + 8 * i) & ~1u, size = Read32(m + info + 8 * i + 4);
        if (off) end = std::max(end, off + size);   // (a .bss has no offset: nothing in the file)
    }
    end = std::max(end, imp + impSize);
    for (uint32_t k = 0; k + 8 <= impSize; k += 8)
    {
        uint32_t rel = Read32(m + imp + k + 4);
        if (rel >= 0x01000000) return 0;
        uint32_t p = rel;
        for (int guard = 0; guard < 0x100000 && Read8(m + p + 2) != 203; guard++) p += 8;
        end = std::max(end, p + 8);
    }
    return end < 0x01000000 ? end : 0;
}

// The SDK's Link() (OSLink.c; OSLink and OSLinkFixed call it) is given a module's file as
// it was loaded. A module the build recompiles comes from a .rel file on the disc
// (tools/rel_modules.py); one a game decrypts or unpacks itself never is one, so it runs in
// the interpreter. F-Zero GX's whole game (module 1, 1.4 MB of code) is encrypted in
// enemy_line/line__.bin, and running it interpreted crashed on bad pointers. So: a module
// with no recompiled version is saved here, before it's linked (OSLinkFixed throws its
// relocations away), as a .rel in the installed game's data (modules_from_memory/), where the
// next build finds it like any other .rel file and recompiles it for any load address.
PPC_OVERRIDE(Link)
{
    uint32_t m = ctx.r[3] | 0x80000000;
    uint32_t id = Read32(m);
    static std::unordered_set<uint32_t> saved;
    if (s_mods.empty() && !s_relById.count(id) && !saved.count(id) && !Disc_DataDir().empty())
    {
        saved.insert(id);
        if (uint32_t size = RelFileSize(m))
        {
            namespace fs = std::filesystem;
            fs::path dir = fs::path(Disc_DataDir()) / "modules_from_memory";
            fs::path file = dir / std::format("module{}.rel", id);
            std::error_code ec;
            fs::create_directories(dir, ec);
            if (!fs::exists(file, ec))
                if (FILE* f = fopen(file.string().c_str(), "wb"))
                {
                    fwrite(PhysPtr(m & 0x1FFFFFFF), 1, size, f);
                    fclose(f);
                    LOG_WARN("module id {} ({} bytes) isn't from a .rel file the build recompiled: saved it to {}; "
                             "build the game's code again to recompile it", id, size, file.string());
                }
        }
    }
    PPC_ORIGINAL(Link);
}

bool Threads_TakeISI(PPCContext& ctx, uint8_t* base, uint32_t addr);   // kernel/threads.cpp
void Threads_VectorReturn(uint32_t target);                           // kernel/threads.cpp

// The experimental fully native mode (config.h fullyNative): the game's own code (main.dol's,
// or a code module's) reached here without a recompiled function, so it would run in the
// interpreter. Discovered_Note has written it to recomp_discovered.txt, which the next build
// reads (tools/build_generated.py discovered_main): a player who finds such code makes it part
// of every later build, as in the usual mode. Here the game stops instead of going on in the
// interpreter, with a report that says so. Code that isn't the game's (a cheat code's, code a
// game puts in memory its own way) still runs in the interpreter.
static void NativeMiss(uint32_t addr, uint32_t lr, bool module)
{
    if (!g_config.fullyNative || !(module || Discovered_InMainCode(addr))) return;
    FATAL("fully native mode: the game ran {} code at {:08x} (called from {:08x}) that isn't in its build yet. "
          "It has been noted: build the game's code again and it will be included.",
          module ? "a code module's" : "main.dol's", addr, lr);
}

extern "C" void ppc_call_indirect(PPCContext& ctx, uint8_t* base, uint32_t addr)
{
    PPCFunc f = ppc_lookup(addr);
    if (!f) [[unlikely]]
    {
        // a call to the Gecko code handler (Project+ calls it itself): the code engine
        // stands in for it, and it returns like the handler would
        if (addr == kGeckoHandlerEntry && Gecko_HandlerCall()) return;
        // a game's own exception vector going back to the interrupted code with a branch
        // (bctr/blr to the saved address) instead of an rfi: the exception is over
        // (Star Wars: The Clone Wars' DSI vector); doesn't return then
        Threads_VectorReturn(Cpu_CodeAddr(addr));
        uint32_t phys = addr & 0x3FFFFFFF;
        bool inRam = (addr >= 0x80000000) && (phys < MEM1_SIZE || (phys >= 0x10000000 && phys < 0x10000000 + MEM2_SIZE));
        // the fake virtual memory at 0x7E000000 is RAM too (kernel/memory.h), and games run
        // code from it: Teen Titans loads code there and calls it (interpreted)
        if (!g_mmuDolphin && addr >= FAKE_VMEM_ADDR && addr - FAKE_VMEM_ADDR < FAKE_VMEM_SIZE) inRam = true;
        if (!inRam || (addr & 3))
        {
            // the hardware would take an ISI: a game with its own ISI vector handles it
            // (kernel/threads.cpp Threads_TakeISI); otherwise it's a crash
            if (Threads_TakeISI(ctx, base, addr)) return;
            FATAL("indirect call to invalid address {:08x} (lr={:08x})", addr, ctx.lr);
        }
        // RECOMP_DUMPMEM2=1: dump MEM2 on the first call into it (input for tools/rso.py)
        static const bool dumpMem2 = getenv("RECOMP_DUMPMEM2") != nullptr;
        if (dumpMem2)
        {
            static bool dumped = false;
            if (!dumped && addr >= 0x90000000)
            {
                dumped = true;
                if (FILE* f = fopen("mem2_dump.bin", "wb")) { fwrite(base + 0x90000000, 1, 0x100000, f); fclose(f); }
            }
        }
        // Module import trampoline (stw r12,4(r1); lis/addi r12,target; mtctr r12;
        // lwz r12,4(r1); bctr): jump straight to the (recompiled) target.
        const uint8_t* p = base + addr;
        auto w = [&](int i) { return _byteswap_ulong(*(const uint32_t*)(p + 4 * i)); };
        if (w(0) == 0x91810004 && (w(1) >> 16) == 0x3D80 && (w(2) >> 16) == 0x398C && w(3) == 0x7D8903A6 && w(4) == 0x81810004 &&
            w(5) == 0x4E800420)
        {
            uint32_t target = (w(1) << 16) + (uint32_t)(int32_t)(int16_t)(w(2) & 0xFFFF);
            Write32(ctx.r[1] + 4, ctx.r[12]);
            ctx.ctr = target;
            if (ppc_lookup(target))
            {
                ppc_call_indirect(ctx, base, target);
                return;
            }
        }
        // RECOMP_DUMPMEM1=1: dump MEM1 (24 MiB) on the first call into MEM1 code that isn't
        // recompiled, i.e. once the game has linked a .rel module (input for tools/rel_dump.py)
        static const bool dumpMem1 = getenv("RECOMP_DUMPMEM1") != nullptr;
        if (dumpMem1 && addr < 0x90000000)
        {
            static bool dumped = false;
            if (!dumped)
            {
                dumped = true;
                if (FILE* f = fopen("mem1_dump.bin", "wb")) { fwrite(base + 0x80000000, 1, MEM1_SIZE, f); fclose(f); }
                LOG_INFO("wrote mem1_dump.bin (first interpreted MEM1 call at {:08x})", addr);
            }
        }
        // linked module code (above main.dol in MEM1, or in MEM2) and no module recompiled
        // for this release: keep what the next build needs. In MEM1 only once the SDK has
        // linked a module (its list at 0x800030C8): code a game loads its own way (NFS
        // Underground's at 80A20824) gives tools/rel_dump.py nothing to recompile
        if (s_rsoBegin == 0 && s_mods.empty() && s_rel.empty() &&
            (addr >= 0x90000000 || (addr >= s_codeEnd && addr < 0x80000000 + MEM1_SIZE && Read32(0x800030C8) != 0)))
            SaveModuleDump(base, addr);
        // a return point main.dol's code reaches by a longjmp-like jump: its continuation
        // and its callers' (Cpu_RunFromReturnPoint)
        if (InRunningProgram(addr) && Cpu_IsReturnPoint(addr, ctx.lr))
        {
            Cpu_RunFromReturnPoint(ctx, base, addr);
            return;
        }
        // main.dol's code entered where the build made no way in (a jump through a register or
        // a function pointer into the middle of a function): that function entered there,
        // compiled now (hot_code.h; the fully native mode waits for it), noted for the next build.
        // The same for another recompiled program in main.dol's place: its own function, from its
        // own build (hot_code.cpp Program)
        if (InRunningProgram(addr))
        {
            // (noted once; its piece once found: per program, g_ppcRelease, as the same address
            // is another function in another program)
            static std::unordered_map<uint64_t, PPCFunc> hotSeen;
            auto [h, first] = hotSeen.try_emplace((uint64_t)g_ppcRelease << 32 | addr, nullptr);
            if (first) Discovered_Note(addr, ctx.lr, DiscoveredKind::Loaded);
            if (!h->second) h->second = HotCode_Find(addr, g_config.fullyNative);
            if (h->second)
            {
                h->second(ctx, base);
                return;
            }
        }
        // a recompiled code module's, entered where the build made no way in: that function of
        // the module linked there now, compiled now the same way (looked up each time: another
        // module may be linked at the same place later, and the piece is that module's)
        {
            const char* mod = nullptr;
            uint32_t at = 0;
            if (Cpu_ModuleAt(addr, &mod, &at))
            {
                // a return point of the module's code a longjmp-like jump reaches (right after a
                // bl, with a saved lr that comes after a bl to somewhere else): the rest of its
                // function and then its callers' up the chain, as for main.dol's above (the
                // piece alone would return to whoever made the jump, not to the saved lr)
                if (ModuleReturnPoint(addr, ctx.lr))
                {
                    Cpu_RunFromReturnPoint(ctx, base, addr);
                    return;
                }
                if (PPCFunc h = HotCode_FindModule(mod, at, g_config.fullyNative))
                {
                    h(ctx, base);
                    return;
                }
            }
        }
        // code the game loaded its own way into RAM (Rogue Leader's and Rebel Strike's, called
        // through a pointer): the function entered there compiled from its bytes in memory, used
        // while they stay the same (hot_code.h HotCode_FindLoaded)
        if (PPCFunc h = LoadedPieceAt(base, addr))
        {
            const uint32_t ret = ctx.lr, sp = ctx.r[1];   // (the call's return address and stack)
            h(ctx, base);
            // The piece ended with a blr to somewhere that isn't its return address while its
            // stack frame is still there (r1 below where it was called): a jump through lr, not
            // a return or a longjmp-like jump (those leave r1 at or above sp). A Wii apploader's
            // init/main/close end with mtlr 0x8132FF80; blr into a stub its entry copied there,
            // which pops the frame and returns to the caller (Metroid Prime Trilogy's launcher).
            // The CPU goes on at lr, as the interpreter did before the piece existed: run from
            // there until the code comes back to ret (GoOnAt: the stub's own piece if there is
            // one). Without this the recompiled caller took the wrong lr for a longjmp and
            // unwound out of __OSBootDolSimple, and the menu went on with the apploader's data
            // over its heap (crash in a destructor at 16801983).
            if (ctx.lr != ret && ctx.r[1] < sp) [[unlikely]]
                GoOnAt(ctx, base, ctx.lr, ret);
            return;
        }
        static std::unordered_map<uint32_t, int> seen;
        if (seen[addr]++ == 0)
        {
            LOG_INFO("interpreting non-recompiled code at {:08x} (lr={:08x})", addr, ctx.lr);
            LogLinkedModules();
            Discovered_Note(addr, ctx.lr, InLinkedModule(addr) ? DiscoveredKind::Module : DiscoveredKind::Loaded);
            NativeMiss(addr, ctx.lr, InLinkedModule(addr));
        }
        Interp_Run(ctx, base, addr);
        return;
    }
    f(ctx, base);
}

// ---------------------------------------------------------------- timebase
// Wii timebase ticks at bus clock / 4 = 243 MHz / 4.
static uint64_t s_qpcFreq, s_qpcStart;
// Guest time = host time + this offset, never less than the last value read (s_tbLast). Idle
// skipping (kernel/scheduler.cpp, Sched_IdleWait) moves it on (Timebase_Skip) and back
// (Timebase_Repay): moved back, guest time stands still until host time has caught up.
static std::atomic<uint64_t> s_tbOffset{ 0 };
static std::atomic<uint64_t> s_tbLast{ 0 };
static uint64_t s_tbAhead = 0;   // skipped and not paid back yet (guest thread only)

// Host counter ticks to time base ticks as one multiply: TB_FREQ / s_qpcFreq in 32.32 fixed
// point, and the TB_FREQ it was made for (RealTicks). The game thread reads the clock very
// often (its idle loop, timers, mftb): the two 64-bit divisions each read took were a good part
// of its time spent on the clock. Rounded down, it reads at most d / 2^32 ticks low (about
// 3 us after a day), steadily, so time stays smooth.
static std::atomic<uint64_t> s_tbMult{ 0 }, s_tbMultFor{ 0 };
static void UpdateTbMult()
{
    if (!s_qpcFreq) return;
    s_tbMult.store((TB_FREQ << 32) / s_qpcFreq, std::memory_order_relaxed);
    s_tbMultFor.store(TB_FREQ, std::memory_order_release);
}

void Timebase_Init()
{
    s_qpcFreq = Platform_PerfFrequency();
    s_qpcStart = Platform_PerfCounter();
    UpdateTbMult();
}

// real time since the start, in time base ticks
static uint64_t RealTicks()
{
    if (!s_qpcFreq) return 0;   // (not started: FIFO playback has no game; the graphics statistics ask anyway)
    uint64_t d = Platform_PerfCounter() - s_qpcStart;
#if defined(__SIZEOF_INT128__)
    if (s_tbMultFor.load(std::memory_order_acquire) == TB_FREQ)
        return (uint64_t)(((unsigned __int128)d * s_tbMult.load(std::memory_order_relaxed)) >> 32);
#endif
    // (exact, with divisions: a compiler without 128-bit integers, or the moment the rate changes)
    uint64_t hi = d / s_qpcFreq;
    uint64_t lo = d % s_qpcFreq;
    return hi * TB_FREQ + lo * TB_FREQ / s_qpcFreq;
}

// Emulation speed (Dolphin's Emulation Speed and its fast-forward hotkey, Timebase_SetSpeed):
// game time runs s_speedPct / 100 times as fast as real time, from the point the speed last
// changed (real s_speedBaseReal = scaled s_speedBaseScaled), so a change makes no jump.
static std::atomic<uint32_t> s_speedPct{ 100 };
static std::atomic<uint64_t> s_speedBaseReal{ 0 }, s_speedBaseScaled{ 0 };
static uint64_t HostTicks()
{
    uint64_t r = RealTicks();
    uint32_t pct = s_speedPct.load(std::memory_order_relaxed);
    if (pct == 100 && s_speedBaseReal.load(std::memory_order_relaxed) == s_speedBaseScaled.load(std::memory_order_relaxed))
        return r;
    uint64_t br = s_speedBaseReal.load(std::memory_order_relaxed);
    return s_speedBaseScaled.load(std::memory_order_relaxed) + (r - br) * pct / 100;
}

void Timebase_SetSpeed(uint32_t percent)
{
    percent = std::clamp<uint32_t>(percent, 10, 1000);
    if (percent == s_speedPct.load()) return;
    // (the scaled time now carries on at the new rate)
    uint64_t r = RealTicks();
    uint64_t now = HostTicks();
    s_speedBaseReal.store(r);
    s_speedBaseScaled.store(now);
    s_speedPct.store(percent);
    LOG_INFO("emulation speed {}%", percent);
}

uint32_t Timebase_Speed() { return s_speedPct.load(); }

// Frozen (Timebase_Freeze): guest time stays at s_tbFrozenAt until the last Timebase_Thaw
static std::mutex s_tbFreezeLock;
static std::atomic<int> s_tbFreeze{ 0 };
static std::atomic<uint64_t> s_tbFrozenAt{ 0 };

uint64_t Timebase_Now()
{
    if (s_tbFreeze.load(std::memory_order_acquire)) return s_tbFrozenAt.load(std::memory_order_relaxed);
    uint64_t v = HostTicks() + s_tbOffset.load(std::memory_order_relaxed);
    // monotonic across threads: a value read once is never followed by a smaller one
    uint64_t last = s_tbLast.load(std::memory_order_relaxed);
    while (v > last && !s_tbLast.compare_exchange_weak(last, v, std::memory_order_relaxed)) {}
    return v > last ? v : last;
}

void Timebase_Skip(uint64_t ticks)
{
    if (Timebase_Frozen()) return;   // (frozen time doesn't move, skipped or not)
    s_tbOffset.fetch_add(ticks, std::memory_order_relaxed);
    s_tbAhead += ticks;
}

uint64_t Timebase_Ahead() { return s_tbAhead; }

// Host ticks until the guest time base reaches tb (0: there). Guest time standing still while
// skipped time is paid back counts: a timer waits this long, not tb - Timebase_Now().
uint64_t Timebase_HostTicksUntil(uint64_t tb)
{
    if (s_tbFreeze.load(std::memory_order_acquire))
    {
        // frozen: not due before the thaw (the timer thread is woken then); a while to wait
        // meanwhile, at least 1 ms so it doesn't spin
        uint64_t f = s_tbFrozenAt.load(std::memory_order_relaxed);
        return (int64_t)(tb - f) > 0 ? std::max<uint64_t>(tb - f, TB_FREQ / 1000) : 0;
    }
    uint64_t at = HostTicks() + s_tbOffset.load(std::memory_order_relaxed);
    // (game ticks to real ones at the emulation speed)
    return (int64_t)(tb - at) > 0 ? (tb - at) * 100 / s_speedPct.load(std::memory_order_relaxed) : 0;
}

void Sched_TimeResumed();   // (kernel/scheduler.cpp: the timer thread looks at its deadline again)

// (test aid: RECOMP_NO_TIME_FREEZE=1, time goes on as before Timebase_Freeze existed)
static const bool s_noFreeze = getenv("RECOMP_NO_TIME_FREEZE") != nullptr;

void Timebase_Freeze()
{
    if (s_noFreeze) return;
    std::lock_guard<std::mutex> lk(s_tbFreezeLock);
    if (s_tbFreeze.load() == 0) s_tbFrozenAt.store(Timebase_Now());
    s_tbFreeze.fetch_add(1, std::memory_order_release);
}

void Timebase_Thaw()
{
    if (s_noFreeze) return;
    {
        std::lock_guard<std::mutex> lk(s_tbFreezeLock);
        if (s_tbFreeze.load() == 1)
        {
            // continue from the frozen value: host time from now on (any time skipped ahead,
            // s_tbAhead, is inside the frozen value and still paid back later)
            uint64_t f = s_tbFrozenAt.load();
            s_tbOffset.store(f - HostTicks());
            s_tbLast.store(f);
        }
        s_tbFreeze.fetch_sub(1, std::memory_order_release);
    }
    Sched_TimeResumed();
}

bool Timebase_Frozen() { return s_tbFreeze.load(std::memory_order_acquire) != 0; }

void Timebase_Repay()
{
    if (!s_tbAhead || Timebase_Frozen()) return;   // (frozen: paid back after the thaw)
    s_tbOffset.fetch_sub(s_tbAhead, std::memory_order_relaxed);
    s_tbAhead = 0;
}

// Pause (window focus loss): the guest thread parks here; on resume the time base
// continues from where it stopped, so game time and scheduled events do not jump.
std::atomic<bool> g_pauseRequested{ false };
void Cpu_PauseIfRequested()
{
    if (!g_pauseRequested.load(std::memory_order_relaxed)) return;
    uint64_t tb = Timebase_Now();
    LOG_INFO("paused");
    while (g_pauseRequested.load()) Platform_SleepMs(20);
    Timebase_Set(tb);
    LOG_INFO("resumed");
}

void Timebase_Set(uint64_t v)
{
    // (may go back: the game setting its time base, a pause ending)
    {
        std::lock_guard<std::mutex> lk(s_tbFreezeLock);
        if (s_tbFreeze.load()) s_tbFrozenAt.store(v);   // (frozen: from v once thawed)
    }
    s_tbOffset.store(v - HostTicks());
    s_tbLast.store(v);
    s_tbAhead = 0;
}

void Timebase_SetFrequency(uint64_t ticksPerSecond)
{
    uint64_t now = Timebase_Now();
    TB_FREQ = ticksPerSecond;
    UpdateTbMult();      // (RealTicks' multiplier for the new rate)
    Timebase_Set(now);   // continue from the same value at the new rate
}

extern "C" uint32_t ppc_mftb(PPCContext& ctx, uint32_t tbr)
{
    uint64_t tb = Timebase_Now();
    return tbr == 269 ? (uint32_t)(tb >> 32) : (uint32_t)tb;
}

// ---------------------------------------------------------------- decrementer
static uint64_t s_decDeadline = 0;
static bool s_decArmed = false;
uint32_t g_lastDecWrite = 0, g_lastDecWriteLr = 0;   // for the decrementer-storm report (threads.cpp)

uint32_t Dec_Read()
{
    int64_t remaining = (int64_t)(s_decDeadline - Timebase_Now());
    return (uint32_t)remaining;
}

void Dec_Write(uint32_t v)
{
    s_decDeadline = Timebase_Now() + (int64_t)(int32_t)v;
    s_decArmed = !(v & 0x80000000);
    Sched_Kick();
}

bool Dec_Expired()
{
    return s_decArmed && (int64_t)(Timebase_Now() - s_decDeadline) >= 0;
}

void Dec_Ack()
{
    s_decArmed = false;
}

uint64_t Dec_Deadline(bool* armed)
{
    *armed = s_decArmed;
    return s_decDeadline;
}

// ---------------------------------------------------------------- SPRs
// The CPU's configuration registers: one set for the whole CPU, whichever guest thread
// runs (each thread's PPCContext holds only what a context switch saves). Kept per
// thread, a setting one thread made was missing in threads created later: Brawl turns the
// locked cache on (HID2 LCE) in one thread and decodes its THP movies in another, whose
// HID2 still said "off", so the decoder stopped with error 28 (locked cache not enabled).
namespace
{
struct CpuSprs
{
    uint32_t hid0 = 0x0011C464;
    uint32_t hid1 = 0;
    uint32_t hid2 = 0xE0000000;   // LSQE | WPE | PSE: quantized loads, write gather, paired singles
    uint32_t hid4 = 0x83900000;
    uint32_t wpar = 0, dmaU = 0, dmaL = 0, l2cr = 0;
    uint32_t sdr1 = 0;   // page table base (no MMU here: kept for reads)
    // BAT registers (528-543 IBAT/DBAT 0-3, 560-575 BAT 4-7), kept for reads (memory is mapped
    // the same whatever they say), with the values the boot ROM / system menu leave (Dolphin's
    // CBoot::SetupBAT): 0x80000000 and 0xC0000000 over MEM1, and MEM2 at 0x90000000 /
    // 0xD0000000 for a Wii. Games read them: F-Zero GX times its CPU by reading IBAT0U in a
    // loop, and a warning per read made that loop crawl until the hang check fired.
    uint32_t bat[48] = {};
    CpuSprs()
    {
        auto set = [&](uint32_t spr, uint32_t v) { bat[spr < 560 ? spr - 528 : spr - 560 + 16] = v; };
        set(528, 0x80001FFF); set(529, 0x00000002);   // IBAT0U/L
        set(536, 0x80001FFF); set(537, 0x00000002);   // DBAT0U/L
        set(538, 0xC0001FFF); set(539, 0x0000002A);   // DBAT1U/L (uncached)
        set(560, 0x90001FFF); set(561, 0x10000002);   // IBAT4U/L
        set(568, 0x90001FFF); set(569, 0x10000002);   // DBAT4U/L
        set(570, 0xD0001FFF); set(571, 0x1000002A);   // DBAT5U/L
    }
    uint32_t& Bat(uint32_t spr) { return bat[spr < 560 ? spr - 528 : spr - 560 + 16]; }
} s_spr;

// a register the runtime doesn't know: say so a few times, not on every access (a game
// that reads one in a loop would spend its time writing the log)
bool WarnSpr(uint32_t spr)
{
    static uint8_t count[1024] = {};
    return count[spr & 1023] < 4 && ++count[spr & 1023];
}

void TlbFlush();   // the paging games' translation cache (below)
}   // namespace

// The segment registers are the CPU's, not a thread's: a thread the game starts after it set
// them sees them too (TimeSplitters: Future Perfect set segment 0xA, then a new thread's
// memcpy into it found SR 0 and its page fault could never be resolved). Generated code of
// the paging games reads and writes them as these pseudo SPR numbers (tools/recomp.py:
// mfsr/mtsr -> ppc_mfspr/ppc_mtspr(PPC_SPR_SR + n)). Older game code writes ctx.sr itself:
// until something writes here, the translation goes on using the thread's own copy.
uint32_t g_cpuSr[16];
bool g_cpuSrSet = false;   // written through PPC_SPR_SR at least once
static constexpr uint32_t PPC_SPR_SR = 0x10000;
// a floating-point program exception (PPC_SPR_FP_EXCEPTION, ppc_context.h): its answer, read back
static thread_local bool t_fpRunAgain = false;
static bool FpProgramException(PPCContext& ctx, uint8_t* base, uint32_t pc);   // (below)

uint32_t Cpu_SegmentReg(const PPCContext& ctx, uint32_t n) { return g_cpuSrSet ? g_cpuSr[n & 15] : ctx.sr[n & 15]; }

extern "C" uint32_t ppc_mfspr(PPCContext& ctx, uint32_t spr)
{
    if (spr - PPC_SPR_SR < 16) return Cpu_SegmentReg(ctx, spr - PPC_SPR_SR);   // mfsr / mfsrin
    if (spr == PPC_SPR_FP_EXCEPTION) return t_fpRunAgain;   // (ppc_context.h ppc_fp_program_exception)
    switch (spr)
    {
    case 18: return ctx.dsisr;
    case 19: return ctx.dar;
    case 22: return Dec_Read();
    case 26: return ctx.srr0;
    case 27: return ctx.srr1;
    case 268: return ppc_mftb(ctx, 268);
    case 269: return ppc_mftb(ctx, 269);
    case 272: case 273: case 274: case 275: return ctx.sprg[spr - 272];
    case 282: return ctx.ear;
    case 287: return 0x00087102;   // PVR: Broadway
    case 920: return s_spr.hid2;
    case 921: return s_spr.wpar;
    case 922: return s_spr.dmaU;
    case 923: return s_spr.dmaL;
    case 936: return ctx.mmcr0;  // UMMCR0
    case 952: return ctx.mmcr0;
    case 956: return ctx.mmcr1;
    case 953: case 954: case 957: case 958: return 0;   // PMC
    case 1008: return s_spr.hid0;
    case 1009: return s_spr.hid1;
    case 1011: return s_spr.hid4;
    case 1017: return s_spr.l2cr;
    case 1019: return ctx.ictc;
    case 1020: case 1021: case 1022: return ctx.thrm[spr - 1020];
    case 25: return s_spr.sdr1;
    default:
        if ((spr >= 528 && spr <= 543) || (spr >= 560 && spr <= 575)) return s_spr.Bat(spr);
        if (WarnSpr(spr)) LOG_WARN("mfspr unhandled spr {} (lr={:08x})", spr, ctx.lr);
        return 0;
    }
}

extern "C" void ppc_mtspr(PPCContext& ctx, uint8_t* base, uint32_t spr, uint32_t v)
{
    if (spr - PPC_SPR_SR < 16)
    {
        // mtsr / mtsrin: the CPU's copy (and this thread's, for code that reads ctx.sr); the
        // cached translations are stale now
        if (!g_cpuSrSet) memcpy(g_cpuSr, ctx.sr, sizeof g_cpuSr);   // (the rest as they were)
        g_cpuSrSet = true;
        g_cpuSr[spr - PPC_SPR_SR] = v;
        ctx.sr[spr - PPC_SPR_SR] = v;
        TlbFlush();
        return;
    }
    if (spr == PPC_SPR_FP_EXCEPTION)
    {
        // a floating-point program exception at the instruction at v (ppc_context.h
        // ppc_fp_program_exception; the answer is read back with ppc_mfspr)
        t_fpRunAgain = FpProgramException(ctx, base, v);
        return;
    }
    switch (spr)
    {
    case 18: ctx.dsisr = v; break;
    case 19: ctx.dar = v; break;
    case 22: g_lastDecWrite = v; g_lastDecWriteLr = ctx.lr; Dec_Write(v); break;
    case 26: ctx.srr0 = v; break;
    case 27: ctx.srr1 = v; break;
    case 284: Timebase_Set((Timebase_Now() & 0xFFFFFFFF00000000ull) | v); break;
    case 285: Timebase_Set((Timebase_Now() & 0xFFFFFFFFull) | ((uint64_t)v << 32)); break;
    case 272: case 273: case 274: case 275: ctx.sprg[spr - 272] = v; break;
    case 282: ctx.ear = v; break;
    case 920: s_spr.hid2 = v; break;
    case 921:
    {
        // the gather pipe is reset: an unfinished burst's bytes are dropped (gx_fifo.cpp)
        s_spr.wpar = v;
        GX_ResetGatherPipe();
        break;
    }
    case 922: s_spr.dmaU = v; break;
    case 923:
        s_spr.dmaL = v;
        if (v & 2)   // DMA trigger (locked cache)
        {
            uint32_t memAddr = s_spr.dmaU & ~31u;
            uint32_t lcAddr = v & ~31u;
            uint32_t len = ((s_spr.dmaU & 0x1F) << 2) | ((v >> 2) & 3);
            if (len == 0) len = 128;
            len *= 32;
            if (v & 0x10)   // load: memory -> locked cache
                memcpy(base + lcAddr, base + memAddr, len);
            else if ((memAddr & 0x1F000000) == 0x08000000)
            {
                // into the EFB: each word is a poke, as Dolphin's DMA_LCToMemory ("Avatar: The
                // Last Airbender (GC) uses this for videos": EFB_Write per 4 bytes)
                for (uint32_t i = 0; i < len; i += 4)
                    EFB_Write32(memAddr + i, ppc_bswap32(*(const uint32_t*)(base + lcAddr + i)));
            }
            else
                memcpy(base + memAddr, base + lcAddr, len);
            s_spr.dmaL &= ~2u;
        }
        break;
    case 952: case 936: ctx.mmcr0 = v; break;
    case 956: ctx.mmcr1 = v; break;
    case 953: case 954: case 957: case 958: break;
    case 1008:
        if (v & 0x00000800)   // ICFI: flash-invalidate the instruction cache
        {
            Interp_ICacheInvalidate(~0u);
            s_mainCheck = true;   // (main.dol's code may have been replaced)
        }
        s_spr.hid0 = v & ~0x00000800u;                      // (the bit clears itself)
        break;
    case 1009: s_spr.hid1 = v; break;
    case 1011: s_spr.hid4 = v; break;
    case 1017: s_spr.l2cr = v; break;
    case 1019: ctx.ictc = v; break;
    case 1020: case 1021: case 1022: ctx.thrm[spr - 1020] = v; break;
    case 25:
        // A game that sets up a page table of its own (F-Zero GX maps data at 0x23800000) has
        // its accesses translated through it, whatever Dolphin's settings say: Dolphin looks
        // every access up in the page table anyway (Source/Core/Core/PowerPC/MMU.cpp
        // TranslateAddress). Its recompiled code must do the translating, so the next build
        // is told (recomp_needs_mmu.txt in the installed game's data: tools/recomp.py
        // sets_page_table); the interpreter does it from now on.
        if (v && !g_mmuGame)
        {
            g_mmuGame = true;
            LOG_INFO("MMU: the game sets up a page table (SDR1 = {:08x}): its accesses are translated through it", v);
            if (!Disc_DataDir().empty())
            {
                std::filesystem::path p = std::filesystem::path(Disc_DataDir()) / "recomp_needs_mmu.txt";
                std::error_code ec;
                if (!std::filesystem::exists(p, ec))
                    if (FILE* f = fopen(p.string().c_str(), "w"))
                    {
                        fprintf(f, "This game sets up a page table of its own (SDR1 = %08x): the build makes its code\n"
                                   "translate memory accesses through it (tools/recomp.py sets_page_table).\n", v);
                        fclose(f);
                        LOG_WARN("MMU: the game's code wasn't built to translate its accesses: build the game's code again");
                    }
            }
        }
        s_spr.sdr1 = v;
        TlbFlush();
        break;
    default:
        // BAT registers: kept for reads, and for the paging games' translation (ppc_mmu_translate)
        if ((spr >= 528 && spr <= 543) || (spr >= 560 && spr <= 575))
        {
            // a paging game's own BAT layout decides its translation: logged (first few)
            static int logged = 0;
            if (g_mmuGame && s_spr.Bat(spr) != v && logged < 24 && ++logged)
                LOG_INFO("MMU: BAT spr {} = {:08x} (was {:08x}), lr {:08x}", spr, v, s_spr.Bat(spr), ctx.lr);
            s_spr.Bat(spr) = v;
            TlbFlush();
            break;
        }
        if (WarnSpr(spr)) LOG_WARN("mtspr unhandled spr {} = {:08x} (lr={:08x})", spr, v, ctx.lr);
        break;
    }
}

// ---------------------------------------------------------------- MMU (paging games)
// Games that keep data in virtual memory paged in from ARAM (Pokemon XD, Spider-Man 2,
// Clone Wars, TimeSplitters Future Perfect, Call of Duty 2: Dolphin's MMU = True) have
// their accesses outside the usual BAT areas translated here (tools/recomp.py needs_mmu ->
// ppc_mmu_ea): the data BATs as the game set them, then the hashed page table (SDR1 and the
// segment registers), as a PowerPC 750 does and Dolphin's MMU.cpp does. A page with no
// entry is a DSI: DAR/DSISR are set and the game's handler runs (it loads the page from
// ARAM and writes its entry), then the access is tried again. Results are kept in a small
// translation cache, emptied by tlbie/tlbia, mtsr, SDR1 or BAT changes.
namespace
{
struct TlbEntry { uint32_t vpage = ~0u, ppage = 0; bool changed = false; };
TlbEntry s_tlb[1024];
uint32_t s_dsiCount = 0;   // page faults handed to the game's handler (for the fatal report)

void TlbFlush() { for (TlbEntry& t : s_tlb) t.vpage = ~0u; }

// the data BATs (0-3, and 4-7): BEPI/BL in the upper word, BRPN in the lower
bool BatTranslate(uint32_t ea, uint32_t& pa)
{
    for (int i = 0; i < 8; i++)
    {
        uint32_t spr = i < 4 ? 536 + 2 * i : 568 + 2 * (i - 4);
        uint32_t u = s_spr.Bat(spr), l = s_spr.Bat(spr + 1);
        if (!(u & 2)) continue;   // not valid in supervisor mode (the game runs supervisor)
        uint32_t mask = ((u >> 2) & 0x7FF) << 17 | 0x1FFFF;
        if ((ea & ~mask) != (u & 0xFFFE0000 & ~mask)) continue;
        pa = (l & 0xFFFE0000 & ~mask) | (ea & mask);
        return true;
    }
    return false;
}

// the hashed page table: primary then secondary PTEG, 8 entries of 8 bytes each
bool PageTableTranslate(PPCContext& ctx, uint32_t ea, bool write, uint32_t& pa)
{
    uint32_t sr = Cpu_SegmentReg(ctx, ea >> 28);   // (the CPU's, not this thread's copy)
    if (sr & 0x80000000) return false;   // a direct-store segment: not used by games
    uint32_t vsid = sr & 0xFFFFFF;
    uint32_t pageIndex = (ea >> 12) & 0xFFFF, api = (ea >> 22) & 0x3F;
    uint32_t htabOrg = s_spr.sdr1 & 0xFFFF0000, hashMask = ((s_spr.sdr1 & 0x1FF) << 10) | 0x3FF;
    uint32_t hash = (vsid & 0x7FFFF) ^ pageIndex;
    for (int h = 0; h < 2; h++, hash = ~hash)
    {
        uint32_t pteg = htabOrg | ((hash & hashMask) << 6);
        uint32_t want = 0x80000000u | (vsid << 7) | ((uint32_t)h << 6) | api;
        for (int k = 0; k < 8; k++)
        {
            uint32_t pteAddr = 0x80000000u | (pteg + 8 * k);
            if (Read32(pteAddr) != want) continue;
            uint32_t pte1 = Read32(pteAddr + 4);
            // referenced, and changed on a write: the game's pager reads these
            uint32_t upd = pte1 | 0x100 | (write ? 0x80 : 0);
            if (upd != pte1) Write32(pteAddr + 4, upd);
            pa = (pte1 & 0xFFFFF000) | (ea & 0xFFF);
            return true;
        }
    }
    return false;
}
}   // namespace

void Threads_TakeException(PPCContext& ctx, uint8_t* base, uint32_t exc);   // kernel/threads.cpp

extern "C" uint32_t ppc_mmu_translate(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t write)
{
    // translation off (MSR[DR] clear: an exception vector's real mode): the address is
    // physical. TimeSplitters' DSI vector saves the registers at physical 005A8FE0.
    if (!(ctx.msr & 0x10))
        return ea < 0x14000000 && (ea < MEM1_SIZE || ea >= 0x10000000) ? 0x80000000u | ea : ea;
    // A game that pages without Dolphin's MMU setting (it set up a page table: SDR1, see
    // above) still has Dolphin's fake VMEM at 0x7E000000, which Dolphin gives games run
    // without MMU before any translation (Source/Core/Core/PowerPC/MMU.cpp): NFS Most Wanted
    // keeps data there and ran as before only with it.
    if (!g_mmuDolphin && ea - FAKE_VMEM_ADDR < FAKE_VMEM_SIZE)
        return ea;
    for (int attempt = 0; attempt < 4; attempt++)
    {
        uint32_t vpage = ea >> 12;
        TlbEntry& t = s_tlb[vpage & 1023];
        if (t.vpage == vpage && (!write || t.changed))
            return 0x80000000u | (t.ppage << 12) | (ea & 0xFFF);
        uint32_t pa;
        if (BatTranslate(ea, pa))
        {
            // A BAT onto RAM (MEM1, or the Wii's MEM2 at 0x10000000) gives the cached mirror
            // the runtime keeps it at. Anything else isn't RAM: the locked cache the OS maps
            // at 0xE0000000 (DBAT3 = E0000000) is the runtime's own area at that address, so
            // the address stays. (Masking it into RAM put Pokemon XD's scratchpad writes on
            // low memory at 0x80000000: the OS globals, interrupt handlers and all.)
            return pa < 0x14000000 ? 0x80000000u | pa : ea;
        }
        if (PageTableTranslate(ctx, ea, write != 0, pa))
        {
            t.vpage = vpage;
            t.ppage = (pa >> 12) & 0x1FFFF;
            t.changed = write != 0;
            return 0x80000000u | (pa & 0x1FFFFFFF);
        }
        // no entry: a DSI for the game's handler (DSISR: page not found, store), then again.
        // The first RECOMP_MMU_LOG (default 8) are logged.
        static int logged = 0;
        static const int logMax = [] { const char* e = getenv("RECOMP_MMU_LOG"); return e ? atoi(e) : 8; }();
        s_dsiCount++;
        if (logged < logMax && ++logged)
        {
            LOG_INFO("MMU: page fault (DSI) at {:08x} ({}), lr {:08x}, SDR1 {:08x}, SR {:08x}, DSI handler {:08x}, "
                     "vector {:08x}, msr {:08x}", ea, write ? "write" : "read", ctx.lr, s_spr.sdr1, Cpu_SegmentReg(ctx, ea >> 28),
                     Read32(0x80003008), Read32(0x80000300), ctx.msr);
            // and the primary PTEG it searched (empty: the game maps pages in its own handler)
            uint32_t sr = Cpu_SegmentReg(ctx, ea >> 28), vsid = sr & 0xFFFFFF;
            uint32_t hash = (vsid & 0x7FFFF) ^ ((ea >> 12) & 0xFFFF);
            uint32_t pteg = (s_spr.sdr1 & 0xFFFF0000) | ((hash & (((s_spr.sdr1 & 0x1FF) << 10) | 0x3FF)) << 6);
            LOG_INFO("  want {:08x}; PTEG {:08x}: {:08x} {:08x} {:08x} {:08x} {:08x} {:08x} {:08x} {:08x}",
                     0x80000000u | (vsid << 7) | ((ea >> 22) & 0x3F), pteg, Read32(0x80000000 | pteg),
                     Read32(0x80000000 | (pteg + 8)), Read32(0x80000000 | (pteg + 16)), Read32(0x80000000 | (pteg + 24)),
                     Read32(0x80000000 | (pteg + 32)), Read32(0x80000000 | (pteg + 40)), Read32(0x80000000 | (pteg + 48)),
                     Read32(0x80000000 | (pteg + 56)));
        }
        ctx.dar = ea;
        ctx.dsisr = 0x40000000u | (write ? 0x02000000u : 0);
        Threads_TakeException(ctx, base, 2 /* OS_ERROR_DSI */);
    }
    // what the handler left: both PTEGs searched (the entry it should have written), and how
    // many page faults it had handled before this one
    {
        uint32_t sr = Cpu_SegmentReg(ctx, ea >> 28), vsid = sr & 0xFFFFFF;
        uint32_t hash = (vsid & 0x7FFFF) ^ ((ea >> 12) & 0xFFFF);
        uint32_t mask = ((s_spr.sdr1 & 0x1FF) << 10) | 0x3FF;
        for (int h = 0; h < 2; h++, hash = ~hash)
        {
            uint32_t pteg = (s_spr.sdr1 & 0xFFFF0000) | ((hash & mask) << 6);
            std::string row;
            for (int k = 0; k < 8; k++)
                row += std::format(" {:08x}/{:08x}", Read32(0x80000000 | (pteg + 8 * k)), Read32(0x80000000 | (pteg + 8 * k + 4)));
            LOG_ERROR("MMU: {} PTEG {:08x} (want {:08x}):{}", h ? "secondary" : "primary", pteg,
                      0x80000000u | (vsid << 7) | ((uint32_t)h << 6) | ((ea >> 22) & 0x3F), row);
        }
        LOG_ERROR("MMU: {} page faults before this one; SR {:08x}, SDR1 {:08x}, msr {:08x}, srr0 {:08x}",
                  s_dsiCount, sr, s_spr.sdr1, ctx.msr, ctx.srr0);
    }
    FATAL("MMU: nothing maps {:08x} even after the game's DSI handler (lr={:08x})", ea, ctx.lr);
}

extern "C" void ppc_tlbie(PPCContext&) { TlbFlush(); }

// The first time the game turns on floating-point exceptions (MSR FE0 0x800 / FE1 0x100): an
// enabled FPSCR exception (e.g. divide by zero with ZE) then traps to its program handler
static void NoteFpExceptionsOn(uint32_t msr, uint32_t lr)
{
    static bool logged = false;
    if (!logged && (msr & 0x0900))
    {
        logged = true;
        LOG_INFO("CPU: the game turned on floating-point exceptions (MSR {:08x}, lr {:08x})", msr, lr);
    }
}

// A floating-point enabled exception (FPSCR FEX with MSR FE0/FE1; ppc_context.h
// ppc_zero_divide) at the instruction at pc: a program exception, as Dolphin's
// GenerateProgramException(FloatingPoint) (SRR1 bit 11, SRR0 = the instruction). The game's
// handler runs now (kernel/threads.cpp Threads_TakeFpException). true: it went back to the
// same instruction, which runs again (as on the hardware; a handler that never moves on loops
// there too, so after many in a row it stops with a message); false: it went past it.
// (reached through ppc_mtspr(PPC_SPR_FP_EXCEPTION, pc); ppc_mfspr of it reads the answer)
uint32_t Threads_TakeFpException(PPCContext& ctx, uint8_t* base, uint32_t pc);   // kernel/threads.cpp
static bool FpProgramException(PPCContext& ctx, uint8_t* base, uint32_t pc)
{
    static int logged = 0;
    static uint32_t againAt = 0, again = 0;
    uint32_t back = Threads_TakeFpException(ctx, base, pc);
    if (logged < 4 && ++logged)
        LOG_INFO("CPU: floating-point exception at {:08x} (FPSCR {:08x} after the handler), back to {:08x}", pc,
                 ctx.fpscr, back);
    back = Cpu_CodeAddr(back);
    if (back == Cpu_CodeAddr(pc + 4))
    {
        again = 0;
        return false;
    }
    if (back == Cpu_CodeAddr(pc))
    {
        again = againAt == pc ? again + 1 : 1;
        againAt = pc;
        if (again > 10000)
            FATAL("the game's floating-point exception handler keeps going back to {:08x}", pc);
        return true;
    }
    // (recompiled code can't go on somewhere else from the middle of a function)
    FATAL("the game's floating-point exception handler at {:08x} goes on at {:08x}, not after the instruction", pc,
          back);
}

extern bool g_irqDeferred;   // threads.cpp: interrupt arrived while MSR[EE] was off
extern "C" void ppc_mtmsr(PPCContext& ctx, uint8_t* base, uint32_t v)
{
    uint32_t old = ctx.msr;
    ctx.msr = v;
    NoteFpExceptionsOn(v, ctx.lr);
    if ((v & MSR_EE) && !(old & MSR_EE) && (g_ppcIrqPending || g_irqDeferred))
    {
        g_irqDeferred = false;
        ppc_check_irq(ctx, base);
    }
}

extern "C" void ppc_sc(PPCContext& ctx, uint8_t* base, uint32_t addr)
{
    // The SDK's system call only synchronises caches (PPCSync); nothing to do.
}

// rfi: used by the SDK's RealMode() helper to jump to a function with translation
// off, and by that function to return (srr0 == lr). Treat as call / return.
extern "C" void ppc_rfi(PPCContext& ctx, uint8_t* base)
{
    ctx.msr = ctx.srr1;
    NoteFpExceptionsOn(ctx.msr, ctx.lr);
    uint32_t t = ctx.srr0;
    // a physical address (real mode) is the cached mirror's; code in the game's virtual
    // memory stays where it is (Cpu_CodeAddr)
    t = Cpu_CodeAddr(t);
    Threads_VectorReturn(t);   // the end of a game's own exception vector: doesn't return
    if (t == ctx.lr)
        return;   // generated code returns right after this call
    // code that isn't a recompiled function start (an exception handler's continuation,
    // Dragon Ball Z: Sagas' crash screen): run like an indirect call, which interprets
    // code in RAM and notes it for the next build, and stops on anything else
    ppc_call_indirect(ctx, base, t);
}

extern "C" void ppc_trap(PPCContext& ctx, uint8_t* base, uint32_t addr, uint32_t to, uint32_t a, uint32_t b)
{
    int32_t sa = (int32_t)a, sb = (int32_t)b;
    bool t = ((to & 16) && sa < sb) || ((to & 8) && sa > sb) || ((to & 4) && sa == sb) ||
             ((to & 2) && a < b) || ((to & 1) && a > b);
    if (t)
        LOG_ERROR("trap at {:08x} (lr={:08x})", addr, ctx.lr);
}

void Interp_RunRest(PPCContext& ctx, uint8_t* base, uint32_t addr, uint32_t ret);
extern "C" void Interp_Run(PPCContext& ctx, uint8_t* base, uint32_t entry);

// Recompiled code reached a word that isn't an instruction it can run (insn: the word on the
// disc when it was built). If the game has written something else there since (code it copies
// in or patches while starting: a function that is data on the disc and code in memory, as in
// a development build of Skate whose code called one at 8044a660), the console runs what is in
// memory: so does the interpreter, from here until the function returns (ret: where it
// returns to); the recompiled function then returns too. The same word as on the disc: the
// code went somewhere it never should (a wrong branch earlier), so the game stops with the
// error, as before.
extern "C" bool ppc_illegal(PPCContext& ctx, uint8_t* base, uint32_t addr, uint32_t insn, uint32_t ret)
{
    uint32_t now = Read32(addr);
    if (now == insn)
    {
        // what got there: the instruction before lr (a bl straight to it, or a bctrl through a
        // pointer in ctr) and ctr; a report then tells a wrong pointer from a call the game makes
        // to code it hasn't put there yet (Skate, Sentry RECOMPARCH-C)
        const uint32_t lr = ctx.lr;
        const bool lrInRam = (lr & 0xE0000000) == 0x80000000 && PhysRangeOk(lr - 4, 4);   // (MEM1 or MEM2)
        const std::string caller = lrInRam ? std::format("{:08x} at {:08x}", Read32(lr - 4), lr - 4) : "none";
        FATAL("illegal instruction {:08x} at {:08x} (the same word as on the disc: the code went somewhere it "
              "shouldn't; lr={:08x}, the instruction before it {}, ctr={:08x})",
              insn, addr, lr, caller, ctx.ctr);
    }
    static std::unordered_set<uint32_t> seen;
    if (seen.insert(addr).second)
        LOG_INFO("code at {:08x} was written while playing ({:08x} on the disc, {:08x} now): interpreting the rest "
                 "of its function (lr={:08x})",
                 addr, insn, now, ctx.lr);
    Interp_RunRest(ctx, base, addr, ret);
    return true;
}

// A blr that jumps instead of returning (tools/recomp.py FuncGen.find_lr_jumps: LR set to a
// constant outside the function, or to an argument): the CPU goes on at LR until the code comes
// back to ret, the jumping function's return address, as on the console (GoOnAt: a function of
// the build there, or loaded code with a piece, runs recompiled: a Wii apploader's
// init/main/close jump to the stub at 8132FF80, which pops their frame and returns to their
// caller; other code in the interpreter); the recompiled function then returns.
extern "C" void ppc_lr_jump(PPCContext& ctx, uint8_t* base, uint32_t ret)
{
    const uint32_t to = ctx.lr;
    static std::unordered_set<uint32_t> seen;
    if (seen.insert(to).second) LOG_INFO("blr as a jump to {:08x} (returns to {:08x})", to, ret);
    GoOnAt(ctx, base, to, ret);
}

extern "C" void ppc_lswi(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t rd, uint32_t nb)
{
    if (nb == 0) nb = 32;
    uint32_t r = rd - 1, i = 0;
    while (nb > 0)
    {
        if (i == 0)
        {
            r = (r + 1) & 31;
            ctx.r[r] = 0;
        }
        ctx.r[r] |= ld8(base, ea) << (24 - i);
        i = (i + 8) & 31;
        ea++;
        nb--;
    }
}

extern "C" void ppc_stswi(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t rs, uint32_t nb)
{
    if (nb == 0) nb = 32;
    uint32_t r = rs - 1, i = 0;
    while (nb > 0)
    {
        if (i == 0) r = (r + 1) & 31;
        st8(base, ea, (ctx.r[r] >> (24 - i)) & 0xFF);
        i = (i + 8) & 31;
        ea++;
        nb--;
    }
}

extern "C" void ppc_lswx(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t rd)
{
    uint32_t n = ctx.xer_bc;
    for (uint32_t k = 0; k < n; k++)
    {
        uint32_t reg = (rd + k / 4) & 31;
        if ((k & 3) == 0) ctx.r[reg] = 0;
        ctx.r[reg] |= ld8(base, ea + k) << (24 - 8 * (k & 3));
    }
}

extern "C" void ppc_stswx(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t rs)
{
    uint32_t n = ctx.xer_bc;
    for (uint32_t k = 0; k < n; k++)
    {
        uint32_t reg = (rs + k / 4) & 31;
        st8(base, ea + k, (ctx.r[reg] >> (24 - 8 * (k & 3))) & 0xFF);
    }
}

// ---------------------------------------------------------------- estimates (exact Gekko tables, from Dolphin)
struct BaseAndDec { int m_base; int m_dec; };
static const BaseAndDec frsqrte_expected[32] = {
    {0x1a7e800, -0x568}, {0x17cb800, -0x4f3}, {0x1552800, -0x48d}, {0x130c000, -0x435},
    {0x10f2000, -0x3e7}, {0x0eff000, -0x3a2}, {0x0d2e000, -0x365}, {0x0b7c000, -0x32e},
    {0x09e5000, -0x2fc}, {0x0867000, -0x2d0}, {0x06ff000, -0x2a8}, {0x05ab800, -0x283},
    {0x046a000, -0x261}, {0x0339800, -0x243}, {0x0218800, -0x226}, {0x0105800, -0x20b},
    {0x3ffa000, -0x7a4}, {0x3c29000, -0x700}, {0x38aa000, -0x670}, {0x3572000, -0x5f2},
    {0x3279000, -0x584}, {0x2fb7000, -0x524}, {0x2d26000, -0x4cc}, {0x2ac0000, -0x47e},
    {0x2881000, -0x43a}, {0x2665000, -0x3fa}, {0x2468000, -0x3c2}, {0x2287000, -0x38e},
    {0x20c1000, -0x35e}, {0x1f12000, -0x332}, {0x1d79000, -0x30a}, {0x1bf4000, -0x2e6},
};
static const BaseAndDec fres_expected[32] = {
    {0x7ff800, 0x3e1}, {0x783800, 0x3a7}, {0x70ea00, 0x371}, {0x6a0800, 0x340}, {0x638800, 0x313},
    {0x5d6200, 0x2ea}, {0x579000, 0x2c4}, {0x520800, 0x2a0}, {0x4cc800, 0x27f}, {0x47ca00, 0x261},
    {0x430800, 0x245}, {0x3e8000, 0x22a}, {0x3a2c00, 0x212}, {0x360800, 0x1fb}, {0x321400, 0x1e5},
    {0x2e4a00, 0x1d1}, {0x2aa800, 0x1be}, {0x272c00, 0x1ac}, {0x23d600, 0x19b}, {0x209e00, 0x18b},
    {0x1d8800, 0x17c}, {0x1a9000, 0x16e}, {0x17ae00, 0x15b}, {0x14f800, 0x15b}, {0x124400, 0x143},
    {0x0fbe00, 0x143}, {0x0d3800, 0x12d}, {0x0ade00, 0x12d}, {0x088400, 0x11a}, {0x065000, 0x11a},
    {0x041c00, 0x108}, {0x020c00, 0x106},
};

static double MakeQuiet(double d)
{
    uint64_t i = std::bit_cast<uint64_t>(d) | (1ull << 51);
    return std::bit_cast<double>(i);
}

extern "C" double ppc_frsqrte(double val)
{
    int64_t integral = std::bit_cast<int64_t>(val);
    int64_t mantissa = integral & ((1LL << 52) - 1);
    const int64_t sign = integral & (1ULL << 63);
    int64_t exponent = integral & (0x7FFLL << 52);
    if (mantissa == 0 && exponent == 0)
        return sign ? -std::numeric_limits<double>::infinity() : std::numeric_limits<double>::infinity();
    if (exponent == (0x7FFLL << 52))
    {
        if (mantissa == 0)
            return sign ? std::numeric_limits<double>::quiet_NaN() : 0.0;
        return MakeQuiet(val);
    }
    if (sign)
        return std::numeric_limits<double>::quiet_NaN();
    if (!exponent)
    {
        do
        {
            exponent -= 1LL << 52;
            mantissa <<= 1;
        } while (!(mantissa & (1LL << 52)));
        mantissa &= (1LL << 52) - 1;
        exponent += 1LL << 52;
    }
    const int64_t exponent_lsb = exponent & (1LL << 52);
    exponent = ((0x3FFLL << 52) - ((exponent - (0x3FELL << 52)) / 2)) & (0x7FFLL << 52);
    integral = sign | exponent;
    const int i = (int)((exponent_lsb | mantissa) >> 37);
    const auto& entry = frsqrte_expected[i / 2048];
    integral |= (int64_t)(entry.m_base + entry.m_dec * (i % 2048)) << 26;
    return std::bit_cast<double>(integral);
}

extern "C" double ppc_fres(double val)
{
    int64_t integral = std::bit_cast<int64_t>(val);
    const int64_t mantissa = integral & ((1LL << 52) - 1);
    const int64_t sign = integral & (1ULL << 63);
    int64_t exponent = integral & (0x7FFLL << 52);
    if (mantissa == 0 && exponent == 0)
        return std::copysign(std::numeric_limits<double>::infinity(), val);
    if (exponent == (0x7FFLL << 52))
    {
        if (mantissa == 0)
            return std::copysign(0.0, val);
        return MakeQuiet(val);
    }
    if (exponent < (895LL << 52))
        return std::copysign((double)std::numeric_limits<float>::max(), val);
    if (exponent >= (1149LL << 52))
        return std::copysign(0.0, val);
    exponent = (0x7FDLL << 52) - exponent;
    const int i = (int)(mantissa >> 37);
    const auto& entry = fres_expected[i / 1024];
    integral = sign | exponent;
    integral |= (int64_t)(entry.m_base - (entry.m_dec * (i % 1024) + 1) / 2) << 29;
    return std::bit_cast<double>(integral);
}
