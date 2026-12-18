// SPDX-License-Identifier: GPL-2.0-or-later
// Gecko codes in the running game: gecko/<game ID>.ini, .txt or .gct next to the program
// (the user folder), run at the start of every frame (runtime/hw/vi.cpp), like the code
// handler on a console. The engine itself is gecko_engine.cpp.
#include "gecko.h"
#include "gecko_engine.h"
#include "../config.h"
#include "../cpu/cpu.h"
#include "../kernel/memory.h"
#include "../kernel/threads.h"
#include "../log.h"
#include "../mods/code_mods.h"
#include "../mods/mods.h"
#include "../game_folder.h"
#include "../platform/platform.h"
#include "../region.h"

#include <algorithm>
#include <cctype>
#include <cstring>

extern "C" void Interp_Run(PPCContext& ctx, uint8_t* base, uint32_t entry);   // cpu/interpreter.cpp
extern "C" void ppc_icbi(uint8_t* base, uint32_t ea);   // cpu/cpu.cpp

#include <atomic>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <utility>

namespace
{
std::unique_ptr<GeckoEngine> s_engine;
std::vector<std::unique_ptr<GeckoEngine>> s_extraEngines;   // a launcher's further lists (Gecko_Init)

uint32_t BE32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
std::vector<std::pair<uint32_t, uint32_t>> s_text;   // [start, end) of main.dol's code sections

std::vector<uint8_t> ReadFile(const std::filesystem::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// the code (.text) sections of the installed main.dol, from its header: 7 offsets,
// then 11 data offsets, 7 + 11 addresses, 7 + 11 sizes (big-endian)
void ReadTextSections(const std::filesystem::path& dol)
{
    s_text.clear();
    std::vector<uint8_t> h = ReadFile(dol);
    if (h.size() < 0x100) return;
    auto be = [&](size_t o) { return (uint32_t)h[o] << 24 | h[o + 1] << 16 | h[o + 2] << 8 | h[o + 3]; };
    for (int i = 0; i < 7; i++)
    {
        uint32_t addr = be(0x48 + 4 * i), size = be(0x90 + 4 * i);
        if (size) s_text.push_back({ addr, addr + size });
    }
}

// Where a code list built into main.dol is loaded (a data section starting with the .gct
// header 00D0C0DE 00D0C0DE): the address of its first line, or 0
uint32_t FindListInGuest(const std::string& dataDir)
{
    std::vector<uint8_t> d = ReadFile(std::filesystem::path(dataDir) / "sys" / "main.dol");
    if (d.size() < 0x100) return 0;
    auto be = [&](size_t o) { return (uint32_t)d[o] << 24 | d[o + 1] << 16 | d[o + 2] << 8 | d[o + 3]; };
    for (int i = 7; i < 18; i++)
    {
        uint32_t off = be(4 * i), addr = be(0x48 + 4 * i), size = be(0x90 + 4 * i);
        if (size >= 16 && off + 8 <= d.size() && be(off) == 0x00D0C0DE && be(off + 4) == 0x00D0C0DE) return addr + 8;
    }
    return 0;
}

bool IsCode(uint32_t a)
{
    uint32_t c = (a & 0x0FFFFFFF) | 0x80000000;   // the uncached mirror holds the same code
    for (auto& [s, e] : s_text)
        if (c >= s && c < e) return true;
    // the code of a module that runs recompiled (wherever the game linked it): a write there
    // would go unseen (and make the module's code differ from the recompiled one)
    return Cpu_IsRecompiledModuleCode(a < 0xC0000000 ? a : a - 0x40000000);
}

// Codes inside if-blocks that the build compiled in (insert assembly, writes into the game's
// code), turned on by the engine (keys, see Gecko_HookKey). A hash set (open addressing, 0 =
// empty): written only by the engine (VI), read by the game's code on the CPU thread, which
// asks for each switched instruction it runs, so a lookup is a probe or two, not a scan.
constexpr uint32_t kHookSlots = 8192;   // a power of two; kept at most half full
std::atomic<uint32_t> s_hookKeys[kHookSlots];
uint32_t s_hookCount = 0;               // engine thread only

uint32_t HookSlotKey(uint32_t key) { return key ? key : 1; }   // 0 marks an empty slot

void HookActivate(uint32_t key)
{
    key = HookSlotKey(key);
    if (s_hookCount >= kHookSlots / 2) return;
    for (uint32_t s = key & (kHookSlots - 1);; s = (s + 1) & (kHookSlots - 1))
    {
        uint32_t k = s_hookKeys[s].load(std::memory_order_relaxed);
        if (k == key) return;   // on already (stays on)
        if (k == 0)
        {
            s_hookKeys[s].store(key, std::memory_order_release);
            // a handful in the log (a big code list turns on hundreds)
            if (++s_hookCount <= 32)
                LOG_INFO("Gecko: code {:08X} inside an if-block turned on (compiled in by the build: an insert or a "
                         "write into the game's code; the build prints its key)", key);
            return;
        }
    }
}
}   // namespace

extern "C" bool Gecko_HookOn(uint32_t key)
{
    key = HookSlotKey(key);
    for (uint32_t s = key & (kHookSlots - 1);; s = (s + 1) & (kHookSlots - 1))
    {
        uint32_t k = s_hookKeys[s].load(std::memory_order_acquire);
        if (k == key) return true;
        if (k == 0) return false;
    }
}

// ------------------------------------------------------------------ game options

// (g_ppcOptions: the game library's, ppc_context.h)

namespace
{
std::unique_ptr<GeckoEngine> s_optionEngine;   // runs the options' data writes while they are on
bool s_optionApplied[PPC_MAX_OPTIONS] = {};      // what the game sees (CPU thread only)
bool s_optionsReady = false;                     // Gecko_Init has set up the options
// what the player chose, for the CPU thread (the settings change g_config on the UI thread)
std::atomic<bool> s_optionWanted[PPC_MAX_OPTIONS];

bool Wanted(uint32_t i)
{
    // an option that follows Video > Widescreen reads that setting (changed by the Video tab)
    return !strcmp(GameOptions_Get(i).setting, "widescreen") ? g_config.widescreen
                                                             : s_optionWanted[i].load(std::memory_order_relaxed);
}

std::string OptionKey(uint32_t i)
{
    return Region_Current().gameId + std::string(".") + GameOptions_Get(i).id;
}

GeckoMemory GameMemory()
{
    GeckoMemory m;
    m.read8 = [](uint32_t a) { return Read8(a); };
    m.read16 = [](uint32_t a) { return Read16(a); };
    m.read32 = [](uint32_t a) { return Read32(a); };
    m.write8 = [](uint32_t a, uint8_t v) { Write8(a, v); };
    m.write16 = [](uint32_t a, uint16_t v) { Write16(a, v); };
    m.write32 = [](uint32_t a, uint32_t v) { Write32(a, v); };
    m.isCode = IsCode;
    m.hookOn = HookActivate;
    return m;
}

// Brings the game in line with the chosen options (start of a frame, CPU thread): the switch
// the code compiled both ways reads, main.dol's data put back for an option turned off, and
// the code engine's list (the options' data writes, run every frame while they are on).
void ApplyOptions()
{
    uint32_t n = std::min<uint32_t>(GameOptions_Count(), PPC_MAX_OPTIONS);
    bool changed = !s_optionEngine;
    for (uint32_t i = 0; i < n; i++)
    {
        bool on = Wanted(i);
        if (on == s_optionApplied[i]) continue;
        const PPCGameOption& o = GameOptions_Get(i);
        if (!on)
            for (uint32_t r = 0; r < o.restoreCount; r++)
                for (uint32_t k = 0; k < o.restores[r].size; k++) Write8(o.restores[r].addr + k, o.restores[r].data[k]);
        s_optionApplied[i] = on;
        g_ppcOptions[i] = on ? 1 : 0;
        changed = true;
        LOG_INFO("game option {}: {}", o.name, on ? "on" : "off");
    }
    if (!changed) return;
    std::vector<GeckoCode> codes;
    for (uint32_t i = 0; i < n; i++)
        if (s_optionApplied[i])
            for (auto& c : Gecko_ParseText(GameOptions_Get(i).codes)) codes.push_back(std::move(c));
    if (!s_optionEngine)
    {
        GeckoMemory m = GameMemory();
        m.codeCompiledIn = true;   // their writes into the code are compiled both ways
        s_optionEngine = std::make_unique<GeckoEngine>(std::move(m));
    }
    s_optionEngine->SetCodes(std::move(codes));
}
}   // namespace

uint32_t GameOptions_Count()
{
    return Region_Selected() && Region_Code().options ? Region_Code().optionCount : 0;
}

const PPCGameOption& GameOptions_Get(uint32_t i) { return Region_Code().options[i]; }

bool GameOptions_IsOn(uint32_t i)
{
    const PPCGameOption& o = GameOptions_Get(i);
    if (!strcmp(o.setting, "widescreen")) return g_config.widescreen;   // follows Video > Widescreen
    auto it = g_config.gameOptions.find(OptionKey(i));
    return it != g_config.gameOptions.end() ? it->second : o.defaultOn;
}

void GameOptions_Set(uint32_t i, bool on, bool save)
{
    const PPCGameOption& o = GameOptions_Get(i);
    if (i < PPC_MAX_OPTIONS) s_optionWanted[i].store(on, std::memory_order_relaxed);
    if (!strcmp(o.setting, "widescreen")) g_config.widescreen = on;   // the setting is the switch
    else if (save && on == o.defaultOn) g_config.gameOptions.erase(OptionKey(i));   // back to the default
    else if (save) g_config.gameOptions[OptionKey(i)] = on;
    if (save) Config_Save();
}

uint32_t GameOptions_PresetCount()
{
    return Region_Selected() && Region_Code().presets ? Region_Code().presetCount : 0;
}

const PPCGamePreset& GameOptions_GetPreset(uint32_t p) { return Region_Code().presets[p]; }

namespace
{
// option i is one the preset turns on ("3,5,8")
bool PresetHas(const PPCGamePreset& p, uint32_t i)
{
    for (const char* s = p.options; *s;)
    {
        if ((uint32_t)strtoul(s, nullptr, 10) == i) return true;
        while (*s && *s != ',') s++;
        if (*s == ',') s++;
    }
    return false;
}
}   // namespace

void GameOptions_ApplyPreset(uint32_t p)
{
    const PPCGamePreset& pr = GameOptions_GetPreset(p);
    for (uint32_t i = 0; i < GameOptions_Count(); i++)
        if (!*GameOptions_Get(i).setting)   // one that follows a setting keeps it
            GameOptions_Set(i, PresetHas(pr, i), false);
    // saved once: g_config.gameOptions the way GameOptions_Set(i, on, true) would leave it
    for (uint32_t i = 0; i < GameOptions_Count(); i++)
    {
        const PPCGameOption& o = GameOptions_Get(i);
        if (*o.setting) continue;
        bool on = PresetHas(pr, i);
        if (on == o.defaultOn) g_config.gameOptions.erase(OptionKey(i));
        else g_config.gameOptions[OptionKey(i)] = on;
    }
    Config_Save();
    LOG_INFO("game options: version {}", pr.name);
}

int GameOptions_CurrentPreset()
{
    for (uint32_t p = 0; p < GameOptions_PresetCount(); p++)
    {
        bool match = true;
        for (uint32_t i = 0; i < GameOptions_Count() && match; i++)
            if (!*GameOptions_Get(i).setting && GameOptions_IsOn(i) != PresetHas(GameOptions_GetPreset(p), i)) match = false;
        if (match) return (int)p;
    }
    return -1;
}

// what Gecko_Init found running (GeckoActive; RetroAchievements is off while any is)
static GeckoActive s_activeCodes;
GeckoActive Gecko_Active() { return s_activeCodes; }

void Gecko_Init(const std::string& gameId, const std::string& dataDir)
{
    s_engine.reset();
    s_extraEngines.clear();
    s_optionEngine.reset();
    std::fill(std::begin(s_optionApplied), std::end(s_optionApplied), false);
    for (uint32_t i = 0; i < PPC_MAX_OPTIONS; i++) g_ppcOptions[i] = 0;   // (a pointer: the library's array)
    s_optionsReady = GameOptions_Count() > 0;
    if (s_optionsReady)
    {
        ReadTextSections(std::filesystem::path(dataDir) / "sys" / "main.dol");
        for (uint32_t i = 0; i < std::min<uint32_t>(GameOptions_Count(), PPC_MAX_OPTIONS); i++)
            s_optionWanted[i].store(GameOptions_IsOn(i), std::memory_order_relaxed);
        LOG_INFO("game options: {} (Game options tab)", GameOptions_Count());
    }
    s_activeCodes = {};
    std::filesystem::path dir = GameFolder_Current() / "gecko";   // the game's own folder in the hub
    std::vector<GeckoCode> codes;
    std::string from;
    // a modded disc's own code list (a Gecko-patched disc): built in,
    // first; its writes into the game's code are compiled into the program
    bool builtin = false;
    size_t builtinLines = 0;
    uint32_t builtinAt = 0;   // its first line's address, when the build says (launcher lists)
    // a launcher's further lists (Project+'s BOOST.GCT): their own engines, as the real
    // handler runs each list where it is
    std::vector<std::pair<uint32_t, std::vector<GeckoCode>>> extra;
    if (Region_Selected() && Region_Code().builtinGct)
    {
        const PPCRegionCode& rc = Region_Code();
        const uint8_t* p = rc.builtinGct;
        if (rc.builtinGctSize >= 4 && memcmp(p, "RCGL", 4) == 0)
        {
            // "RCGL", then per list: its header's address and size (big-endian), its .gct
            // (tools/recomp.py, from tools/stage.py launcher_codes)
            size_t o = 4;
            while (o + 8 <= rc.builtinGctSize)
            {
                uint32_t addr = BE32(p + o), size = BE32(p + o + 4);
                o += 8;
                if (o + size > rc.builtinGctSize) break;
                std::vector<GeckoCode> c = Gecko_ParseGct(std::vector<uint8_t>(p + o, p + o + size),
                                                          std::format("the code list at {:08X}", addr));
                o += size;
                size_t n = 0;
                for (auto& x : c) n += x.lines.size();
                LOG_INFO("Gecko: the launcher's code list at {:08X} ({} lines) runs every frame", addr, n);
                if (!builtin)
                {
                    builtin = true;
                    builtinLines = n;
                    builtinAt = addr + 8;
                    for (auto& x : c) codes.push_back(std::move(x));
                }
                else
                    extra.push_back({ addr + 8, std::move(c) });
            }
        }
        else
        {
            std::vector<GeckoCode> c = Gecko_ParseGct(std::vector<uint8_t>(p, p + rc.builtinGctSize), "the disc's code list");
            for (auto& x : c) builtinLines += x.lines.size();
            LOG_INFO("Gecko: the disc's own code list ({} lines) runs every frame", builtinLines);
            for (auto& x : c) codes.push_back(std::move(x));
            builtin = true;
        }
    }
    s_activeCodes.discList = builtin;
    for (const char* ext : { ".ini", ".txt", ".gct" })
    {
        std::filesystem::path p = dir / (gameId + ext);
        std::error_code ec;
        if (!std::filesystem::exists(p, ec)) continue;
        std::vector<uint8_t> d = ReadFile(p);
        std::vector<GeckoCode> c = std::string(ext) == ".gct" ? Gecko_ParseGct(d, p.filename().string())
                                                              : Gecko_ParseText(std::string(d.begin(), d.end()));
        LOG_INFO("Gecko: {} enabled code(s) in {}", c.size(), p.string());
        s_activeCodes.player += (int)c.size();
        for (auto& x : c) codes.push_back(std::move(x));
    }
    // the Gecko codes of the enabled mods (their gecko/ files; code_mods.h), in load order.
    // The parts that change the game's code are in the program only when it was built with
    // the mod; the rest (writes to data, ifs, ...) runs here every frame.
    for (const ModInfo& m : Mods_Loaded())
    {
        if (!m.enabled || !m.forRelease) continue;
        for (const std::string& part : CodeMods_Scan(m.dir).parts)
        {
            if (part.rfind("Gecko codes ", 0) != 0) continue;
            std::string rel = part.substr(12);
            std::filesystem::path p = m.dir / std::filesystem::path(std::u8string(rel.begin(), rel.end()));
            std::string stem = p.stem().string();
            if (stem.size() == 6 && _stricmp(stem.c_str(), gameId.c_str()) != 0 &&
                std::all_of(stem.begin(), stem.end(), [](unsigned char ch) { return isalnum(ch) != 0; }))
                continue;   // a Dolphin <game ID>.ini for another release
            std::vector<uint8_t> d = ReadFile(p);
            std::vector<GeckoCode> c = Gecko_ParseGct(d, m.title);
            if (c.empty()) c = Gecko_ParseText(std::string(d.begin(), d.end()));
            for (auto& x : c) x.name = m.title + ": " + x.name;
            LOG_INFO("Gecko: {} enabled code(s) from the mod {} ({})", c.size(), m.title, rel);
            s_activeCodes.fromMods += (int)c.size();
            for (auto& x : c) codes.push_back(std::move(x));
        }
    }
    if (codes.empty()) return;
    ReadTextSections(std::filesystem::path(dataDir) / "sys" / "main.dol");

    GeckoMemory m;
    m.read8 = [](uint32_t a) { return Read8(a); };
    m.read16 = [](uint32_t a) { return Read16(a); };
    m.read32 = [](uint32_t a) { return Read32(a); };
    m.write8 = [](uint32_t a, uint8_t v) { Write8(a, v); };
    m.write16 = [](uint32_t a, uint16_t v) { Write16(a, v); };
    m.write32 = [](uint32_t a, uint32_t v) { Write32(a, v); };
    m.isCode = IsCode;
    m.hookOn = HookActivate;
    // the disc's list: its code writes are compiled in (no "bake it in" reports for them),
    // and it is in memory already, loaded with main.dol at the address of the data section
    // that holds it (00D0C0DE header, then the lines), where codes that use the address of
    // their own lines (46/4E) expect it
    m.codeCompiledIn = builtin;
    if (builtin) m.listInGuest = builtinAt ? builtinAt : FindListInGuest(dataDir), m.listLines = builtinLines;
    // a list copied into the code handler's area goes after the inserted codes' words there
    // (Gecko_RunFrame writes them from the region's caveWords)
    if (Region_Selected())
    {
        const PPCRegionCode& rc = Region_Code();
        uint32_t end = rc.caveBase + 4 * rc.caveCount;
        if (rc.caveCount && rc.caveBase < kGeckoListEnd && end > kGeckoListBase) m.freeFrom = end;
    }
    // execute assembly (C0): run its PowerPC in the interpreter as a call, on a copy of the
    // running thread's registers with the stack moved below its frame (as the real handler
    // runs it from its hook, inside the game's thread)
    m.execute = [](uint32_t addr) {
        if (!g_curThread) return;
        PPCContext c = g_curThread->ctx;
        c.r[1] = (c.r[1] - 0x400) & ~15u;
        // the handler's own registers that codes use: r15 its place in the list (the code's
        // line), r31 the base of its area (80000000: Project+'s lavaInjectLoader reads
        // 0x17F4(r31) and clears it; with the game's r31 that would be a random address)
        c.r[15] = addr - 8;
        c.r[31] = 0x80000000;
        Interp_Run(c, g_base, addr);
    };
    // insert assembly done in memory into the recompiled code (D2/F4 at the pointer): what the
    // real handler's icbi does, which here tells the CPU the code there changed (cpu.cpp: that
    // code runs in the interpreter, and the next build checks the instruction)
    m.codeWritten = [](uint32_t addr) { ppc_icbi(g_base, addr); };
    // the launcher's further lists: the same, each at its own place
    s_extraEngines.clear();
    for (auto& [at, c] : extra)
    {
        GeckoMemory e = m;
        e.listInGuest = at;
        e.listLines = 0;
        for (auto& x : c) e.listLines += x.lines.size();
        s_extraEngines.push_back(std::make_unique<GeckoEngine>(std::move(e)));
        s_extraEngines.back()->SetCodes(std::move(c));
    }
    s_engine = std::make_unique<GeckoEngine>(std::move(m));
    s_engine->SetCodes(std::move(codes));
}

bool Gecko_HandlerCall()
{
    // a code list built in (a launcher's or a modded disc's): the program's code engine is
    // its handler. Project+ calls the handler itself right after the game sets up memory and
    // after it loads modules, so its codes apply at once: the engine runs a pass then too.
    if (!s_engine) return false;
    Gecko_RunFrame();
    return true;
}

void Gecko_RunFrame()
{
    // the inserted codes' words at their cave addresses (PPCRegionCode::caveWords), once the
    // game runs: a code that reads data from its own PowerPC finds it there, as on a console
    // where the code handler copies the codes into this area
    static const PPCRegionCode* cavesFor = nullptr;
    if (Region_Selected() && cavesFor != &Region_Code())
    {
        cavesFor = &Region_Code();
        for (uint32_t k = 0; k < cavesFor->caveCount; k++) Write32(cavesFor->caveBase + 4 * k, cavesFor->caveWords[k]);
    }
    if (s_optionsReady)
    {
        ApplyOptions();
        for (auto& p : s_optionEngine->RunFrame()) LOG_WARN("game option code: {}", p);
    }
    if (!s_engine) return;
    for (auto& p : s_engine->RunFrame()) LOG_WARN("Gecko: {}", p);
    for (auto& e : s_extraEngines)
        for (auto& p : e->RunFrame()) LOG_WARN("Gecko: {}", p);
}
