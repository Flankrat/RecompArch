// SPDX-License-Identifier: GPL-3.0-or-later
// The game's recompiled code as a library of its own (game_dll.h). The program hands the
// library its functions (PPCHostApi) and gets the releases' code and the addresses of the
// variables the code shares with the runtime (PPCGameModule).
#include "game_dll.h"
#include "../game_addrs.h"
#include "../game_folder.h"
#include "../mods/code_mods.h"
#include "../log.h"
#include "../audio/dsp_lle/dsp_lle.h"
#include "cpu.h"
#include "cpu_fma3.h"
#include "game_dll_open.h"
#include "game_dll_stamp.h"
#include "host_fma.h"
#include "../platform/library_check.h"
#include "../platform/platform.h"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../platform/quiet_load.h"
#else
#include <dlfcn.h>
#endif

// This file works with the shared variables' real names (ppc_context.h maps them to the
// library's for the rest of the runtime)
#undef g_ppcIrqPending
#undef g_tasProbe
#undef g_ppcOptions
#undef g_ppcRelease
#undef g_ppcDelta
#undef g_ppcModDelta
#undef g_cfgFrameRate
#undef g_ppcPipeN
#undef g_ppcPipeBuf

// every recipe's stamp, made with this program (tools/code_stamp.py --cpp, run by CMake;
// empty when the build had no Python)
struct CodeStamp { const char* game; const char* stamp; };
extern const CodeStamp g_codeStamps[];

namespace
{
// The shared variables until a library is loaded (what the runtime sets before that, e.g. the
// frame rate from the settings, is copied into the library when it loads). Same defaults as
// the library's own (game_dll_support.cpp).
volatile uint32_t s_irqPending[1];
uint32_t s_tasProbe[16];
volatile uint8_t s_options[PPC_MAX_OPTIONS];
uint32_t s_release[1];
uint32_t s_delta[PPC_MAX_DELTAS];
uint32_t s_modDelta[PPC_MAX_MOD_DELTAS];
uint32_t s_frameRate[1] = {30};
uint32_t s_pipeN[1] = {0};
uint8_t s_pipeBuf[PPC_PIPE_STAGE + 8] = {};

// the loaded libraries by path (kept until the program ends: their code tables stay in use)
std::map<std::filesystem::path, const PPCGameModule*> s_loaded;
// each loaded library's recompiled DSP microcode (its RecompGame_DspPrograms, which libraries
// from before the fully native mode don't have: null), for the DSP (audio/dsp_lle/dsp_lle.h)
std::map<std::filesystem::path, const void* const*> s_dspPrograms;
std::map<std::filesystem::path, int> s_dspVersion;   // (which kind of list: DSPLLE_SetGamePrograms)
std::map<std::filesystem::path, const PPCContinuation*> s_conts;   // (its continuations: RecompGame_Continuations)
const PPCGameModule* s_current = nullptr;   // the one the runtime uses now
std::filesystem::path s_currentPath;
const GameInfo* s_currentGame = nullptr;

// RECOMP_NO_NATIVE=Name,Name (test aid, e.g. GXSetGPFifo,GXSetGPMetric): those overrides are
// left out when a library is loaded, so the game's own code runs for them (to find which native
// function a problem comes from without rebuilding the game's code, as RECOMP_NATIVE_SKIP does
// at build time). Each one left out is logged once per library.
bool NativeOff(const char* ovrName)
{
    static const std::string list = [] { const char* e = getenv("RECOMP_NO_NATIVE"); return e ? "," + std::string(e) + "," : std::string(); }();
    return !list.empty() && list.find("," + std::string(ovrName + 4) + ",") != std::string::npos;   // (past "ovr_")
}
// the runtime's override of a game function, by name ("ovr_OSReport"; game_addrs.h)
PPCFunc FindOverride(const char* name)
{
    for (const PPCOverrideReg* r = PPCOverrideReg::s_last; r; r = r->next)
        if (!std::strcmp(r->name, name))
        {
            if (r->orig && NativeOff(name))
            {
                LOG_INFO("native function left out (RECOMP_NO_NATIVE): {} runs the game's own code", name + 4);
                return r->orig;
            }
            return r->fn;
        }
    LOG_ERROR("game code library: it calls {}, which this program doesn't have", name);
    return nullptr;
}
// the C library's rounding, so the library rounds exactly as the program's own code does
double Nearbyint(double x) { return std::nearbyint(x); }
double Trunc(double x) { return std::trunc(x); }
double Ceil(double x) { return std::ceil(x); }
double Floor(double x) { return std::floor(x); }
// and its fused multiply-add (the double fmadd family, the shared single-precision rule): the
// program's own (host_fma.h), which gives the same bits on every machine, also where the C
// library's fma is a software routine (a PC without FMA3)
double FusedMultiplyAdd(double x, double y, double z) { return Recomp_FusedMultiplyAdd(x, y, z); }

#if defined(__x86_64__) || defined(_M_X64)
// Whether this processor runs "fma3" libraries (cpu_fma3.h, asked once), unless the test
// override says it doesn't (RECOMP_TEST_NO_FMA3, as tools/build_game_dll.py reads it)
bool CpuRunsFma3()
{
    static const bool runs = [] {
        if (const char* e = getenv("RECOMP_TEST_NO_FMA3"))
        {
            std::string v = e;
            for (char& c : v) c = (char)std::tolower((unsigned char)c);
            if (v == "1" || v == "true" || v == "yes" || v == "on")
            {
                LOG_INFO("game code: RECOMP_TEST_NO_FMA3 is set: this processor counts as one without FMA3");
                return false;
            }
        }
        return GameDll_CpuHasFma3();
    }();
    return runs;
}
#endif

// what the program hands every library
PPCHostApi MakeApi()
{
    PPCHostApi api{};
    api.version = PPC_HOST_API_VERSION;
    api.size = sizeof(PPCHostApi);
#define PPC_HOST_FILL(r, n, p, a) api.n = &::n;
    PPC_HOST_FUNCS(PPC_HOST_FILL)
#undef PPC_HOST_FILL
    api.nearbyint_ = Nearbyint;
    api.trunc_ = Trunc;
    api.ceil_ = Ceil;
    api.floor_ = Floor;
    api.fma_ = FusedMultiplyAdd;
    api.override_ = FindOverride;
    api.hw_ = &g_ppcHw;   // (hw/mmio.cpp: the lowered hardware register accesses)
    return api;
}

// Points the runtime at a library's variables, carrying over what they hold now
void UseVars(const PPCGuestVars& vars)
{
#define PPC_GUEST_MOVE(t, n, c) \
    if (vars.n != g_ppcGuest.n) std::memcpy((void*)vars.n, (const void*)g_ppcGuest.n, sizeof(t) * ((c) ? (c) : 1));
    PPC_GUEST_VARS(PPC_GUEST_MOVE)
#undef PPC_GUEST_MOVE
    g_ppcGuest = vars;
}
}   // namespace

bool GameDll_RefusedHere(const std::filesystem::path& lib)
{
#if defined(__x86_64__) || defined(_M_X64)
    // (the file is read only on a processor without FMA3: GameDll_FileVariant, game_dll_stamp.h)
    return !CpuRunsFma3() && GameDll_FileVariant(lib) == "fma3";
#else
    (void)lib;
    return false;   // (ARM64: one variant, which every processor runs)
#endif
}

// in PPC_GUEST_VARS order
extern "C" PPCGuestVars g_ppcGuest = {s_irqPending, s_tasProbe, s_options, s_release,
                                      s_delta, s_modDelta, s_frameRate, s_pipeN, s_pipeBuf};

std::filesystem::path GameDll_PathFor(const GameInfo& game, const std::string& profile)
{
#ifdef _WIN32
    const char* ext = ".dll";
#elif defined(__APPLE__)
    const char* ext = ".dylib";
#else
    const char* ext = ".so";
#endif
    // the game's own folder in the hub (games/<game>/game_code/), else next to the exe; a
    // build with code mods has the set's profile in its name
    return GameFolder_Of(game) / "game_code" / (std::string(game.id) + (profile.empty() ? "" : "-" + profile) + ext);
}

std::filesystem::path GameDll_Path(const GameInfo& game, const std::vector<std::filesystem::path>& codeMods)
{
    return GameDll_PathFor(game, CodeMods_ProfileId(codeMods));
}

std::filesystem::path GameDll_LoadedPath() { return s_currentPath; }

std::vector<std::filesystem::path> GameDll_OtherBuilds(const GameInfo& game, uint64_t* bytes)
{
    namespace fs = std::filesystem;
    fs::path plain = GameDll_Path(game);
    std::string prefix = std::string(game.id) + "-";
    std::vector<fs::path> out;
    if (bytes) *bytes = 0;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(plain.parent_path(), ec))
    {
        fs::path p = e.path();
        std::string name = p.filename().string();
        // <game id>-<12 hex digits>.dll: a build with code mods (not <id>-build.log and the like)
        if (p.extension() != plain.extension() || name.rfind(prefix, 0) != 0 || p.stem().string().size() != prefix.size() + 12)
            continue;
        if (!s_currentPath.empty() && fs::equivalent(p, s_currentPath, ec)) continue;
        out.push_back(p);
        if (bytes)
            for (const char* ext : { "", ".ico", ".png" })
            {
                fs::path f = *ext ? fs::path(p).replace_extension(ext) : p;
                if (fs::exists(f, ec)) *bytes += fs::file_size(f, ec);
            }
    }
    return out;
}

bool GameDll_RemoveOtherBuilds(const GameInfo& game, std::string& error)
{
    namespace fs = std::filesystem;
    for (const fs::path& p : GameDll_OtherBuilds(game))
        for (const char* ext : { "", ".ico", ".png" })
        {
            fs::path f = *ext ? fs::path(p).replace_extension(ext) : p;
            std::error_code ec;
            fs::remove(f, ec);
            if (ec)
            {
                error = std::format("cannot remove {} ({})", f.string(), ec.message());
                return false;
            }
        }
    LOG_INFO("game code: removed the builds for other code mods of {}", game.id);
    return true;
}

const PPCRegionCode* const* GameDll_Load(const GameInfo& game, const std::string& releaseId, std::string& error)
{
    // the build with the code mods that are on, else the plain game's
    std::vector<std::filesystem::path> mods = CodeMods_EnabledDirs(releaseId);
    std::filesystem::path path = GameDll_Path(game, mods);
    std::error_code ec;
    if (!mods.empty())
    {
        std::string names;
        for (const auto& d : mods) names += (names.empty() ? "" : ", ") + d.filename().string();
        LOG_INFO("game code: code mods on for {}: {} (build {})", releaseId, names, path.filename().string());
    }
    if (!mods.empty() && !std::filesystem::exists(path, ec))
    {
        LOG_INFO("game code: no build with the {} code mod(s) that are on ({}); using the game's own", mods.size(),
                 path.filename().string());
        path = GameDll_Path(game);
    }
    if (auto it = s_loaded.find(path); it != s_loaded.end())
    {
        UseVars(it->second->vars);
        DSPLLE_SetGamePrograms(s_dspPrograms[path], s_dspVersion[path]);
        Cpu_SetContinuations(s_conts[path]);
        s_current = it->second;
        s_currentPath = path;
        s_currentGame = &game;
        return it->second->codes;
    }
    if (!std::filesystem::exists(path, ec))
    {
        error = std::format("the game's code is not built yet ({})", path.string());
        return nullptr;
    }
#if defined(__x86_64__) || defined(_M_X64)
    // A library of the "fma3" variant may use AVX and FMA instructions anywhere, even in what
    // runs while it loads, so on a processor without them it isn't loaded at all: its variant is
    // read from the stamp in the file instead. The launcher then builds it again, plain on this
    // PC (tools/build_game_dll.py). The file is only read on such a processor.
    // RECOMP_TEST_NO_FMA3=1 (tests only, players never set it) makes this processor count as
    // one without FMA3, here and in the build scripts.
    if (GameDll_RefusedHere(path))
    {
        error = std::format("the game's code ({}) was built for a processor with FMA3 instructions, which this "
                            "PC's processor lacks; build it again", path.string());
        LOG_WARN("game code: {}", error);
        return nullptr;
    }
#endif
    // (Linux' loader takes a library cut short without a word: library_check.h)
    if (const std::string problem = LibraryFile_Problem(path); !problem.empty())
    {
        error = std::format("the game's code ({}) is damaged: {}; build it again", path.string(), problem);
        LOG_WARN("game code: {}", error);
        return nullptr;
    }
    // load it and find its entry point
    using InitFn = const PPCGameModule* (*)(const PPCHostApi*);
    // (a file a build has replaced since it was loaded: the new one, game_dll_open.h)
    std::string why;
#ifdef _WIN32
    HMODULE lib = (HMODULE)GameDll_OpenFile(path, why);
    InitFn init = lib ? (InitFn)GetProcAddress(lib, "RecompGame_Init") : nullptr;
#else
    void* lib = GameDll_OpenFile(path, why);
    InitFn init = lib ? (InitFn)dlsym(lib, "RecompGame_Init") : nullptr;
#endif
    if (!init)
    {
        error = std::format("the game's code ({}) can't be loaded{}; build it again", path.string(),
                            why.empty() ? "" : " (" + why + ")");
        LOG_WARN("game code: {}", error);
        return nullptr;
    }
    static const PPCHostApi api = MakeApi();
    const PPCGameModule* m = init(&api);
    if (!m || m->version != PPC_GAME_MODULE_VERSION || m->size != sizeof(PPCGameModule))
        error = std::format("the game's code ({}) was built for another version of this program; build it again",
                            path.string());
    else if (m->error)
        error = std::format("the game's code ({}): {}", path.string(), m->error);
    if (!error.empty())
    {
        // (logged with the library's stamp: before, a report didn't say why the hub asked for a build)
        LOG_WARN("game code: {} (its stamp: {})", error, m && m->version == PPC_GAME_MODULE_VERSION && m->codeStamp ? m->codeStamp : "not read");
        return nullptr;   // (left loaded: unloading code that ran is not worth the risk)
    }
    LOG_INFO("game code: {} ({})", path.string(), m->codeStamp ? m->codeStamp : "no stamp");
    s_loaded[path] = m;
    // (optional: the recompiled DSP microcode, tools/build_generated.py; dsp_programs.cpp)
    // (RecompGame_DspPrograms3 and 2: with their runs of steps, which in a library of 3 end after a mailbox
    // access; libraries made before list only the first)
    using DspFn = const void* const* (*)();
#ifdef _WIN32
    DspFn dsp3 = (DspFn)GetProcAddress(lib, "RecompGame_DspPrograms3");
    DspFn dsp2 = (DspFn)GetProcAddress(lib, "RecompGame_DspPrograms2");
    DspFn dsp = (DspFn)GetProcAddress(lib, "RecompGame_DspPrograms");
#else
    DspFn dsp3 = (DspFn)dlsym(lib, "RecompGame_DspPrograms3");
    DspFn dsp2 = (DspFn)dlsym(lib, "RecompGame_DspPrograms2");
    DspFn dsp = (DspFn)dlsym(lib, "RecompGame_DspPrograms");
#endif
    s_dspPrograms[path] = dsp3 ? dsp3() : dsp2 ? dsp2() : dsp ? dsp() : nullptr;
    s_dspVersion[path] = dsp3 ? 3 : dsp2 ? 2 : 1;
    DSPLLE_SetGamePrograms(s_dspPrograms[path], s_dspVersion[path]);
    // (optional: continuations for return points longjmp-like jumps reach, tools/recomp.py)
    using ContFn = const PPCContinuation* (*)();
#ifdef _WIN32
    ContFn conts = (ContFn)GetProcAddress(lib, "RecompGame_Continuations");
#else
    ContFn conts = (ContFn)dlsym(lib, "RecompGame_Continuations");
#endif
    s_conts[path] = conts ? conts() : nullptr;
    Cpu_SetContinuations(s_conts[path]);
    UseVars(m->vars);
    s_current = m;
    s_currentPath = path;
    s_currentGame = &game;
    if (GameDll_Outdated(game))
    {
        std::string want;
        for (const std::string& part : GameDll_ExpectedStamp(game)) want += part;
        LOG_WARN("game code: made from other scripts or recipes than this program; build it again (this program's stamp: {})", want);
    }
    return m->codes;
}

PPCFunc GameDll_LoadPiece(const std::filesystem::path& path, std::string& error, const uint32_t** code)
{
    using InitFn = PPCFunc (*)(const PPCHostApi*, const PPCGuestVars*, const char**);
    using CodeFn = const uint32_t* (*)();
    if (code) *code = nullptr;
    if (error = LibraryFile_Problem(path); !error.empty()) return nullptr;   // (cut short: library_check.h)
#ifdef _WIN32
    HMODULE lib = Platform_LoadLibraryQuiet(path.wstring().c_str());   // (no "Bad Image" box: quiet_load.h)
    InitFn init = lib ? (InitFn)GetProcAddress(lib, "RecompHot_Init") : nullptr;
    CodeFn codeFn = lib ? (CodeFn)GetProcAddress(lib, "RecompHot_Code") : nullptr;
#else
    void* lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    InitFn init = lib ? (InitFn)dlsym(lib, "RecompHot_Init") : nullptr;
    CodeFn codeFn = lib ? (CodeFn)dlsym(lib, "RecompHot_Code") : nullptr;
#endif
    if (code)
    {
        // (pieces from before it existed, and pieces of main.dol's code: none)
        const uint32_t* c = codeFn ? codeFn() : nullptr;
        *code = c && c[1] > c[0] ? c : nullptr;
    }
    if (!init)
    {
        error = "can't be loaded";
        return nullptr;
    }
    static const PPCHostApi api = MakeApi();
    const char* why = nullptr;
    PPCFunc fn = init(&api, &g_ppcGuest, &why);   // (the variables of the library in use now)
    if (!fn) error = why ? why : "no function";
    return fn;   // (left loaded either way, as the game's library is)
}

std::string GameDll_CurrentStamp()
{
    return s_current && s_current->codeStamp ? s_current->codeStamp : "";
}

void GameDll_ForgetLoaded()
{
    // (the old libraries stay mapped: a pointer into one may still be around somewhere.
    // GameDll_OpenFile loads the file a build put in their place)
    s_loaded.clear();
    s_dspPrograms.clear();
    s_dspVersion.clear();
    s_conts.clear();
    s_current = nullptr;
    s_currentPath.clear();
    s_currentGame = nullptr;
}

std::vector<std::string> GameDll_ExpectedStamp(const GameInfo& game)
{
    for (const CodeStamp* s = g_codeStamps; s->game; s++)
        if (!std::strcmp(s->game, game.id)) return { s->stamp };
    // an experimental game: its recipe was made on this PC, so only the scripts' part of its
    // stamp is known here (tools/code_stamp.py tools_part, the "*" row): "gen:<that>." and
    // the library part. Before, the program had no stamp for these games at all: an update
    // with new scripts offered only the built-in games for building again (the user's
    // brother's Build all listed 4 games).
    if (game.experimental)
        for (const CodeStamp* s = g_codeStamps; s->game; s++)
            if (!std::strcmp(s->game, "*"))
            {
                std::string st = s->stamp;   // "gen:<tools> lib:<lib>"
                size_t sp = st.find(' ');
                if (sp == std::string::npos) return {};
                return { st.substr(0, sp) + ".", st.substr(sp) };
            }
    return {};
}

namespace
{
// <library>.verified's two lines (GameDll_StandsFor), false without the file
bool ReadVerified(const std::filesystem::path& lib, std::string& built, std::string& standsFor)
{
    std::filesystem::path note = lib;
    note += ".verified";
    std::ifstream f(note);
    if (!f || !std::getline(f, built) || !std::getline(f, standsFor)) return false;
    for (std::string* s : { &built, &standsFor })
        while (!s->empty() && (s->back() == '\r' || s->back() == ' ')) s->pop_back();
    return !built.empty() && !standsFor.empty();
}
}   // namespace

std::string GameDll_VerifiedFor(const std::filesystem::path& lib)
{
    std::string built, standsFor;
    return ReadVerified(lib, built, standsFor) ? built : std::string();
}

bool GameDll_StandsFor(const std::filesystem::path& lib, const std::string& built, const std::vector<std::string>& want)
{
    std::string noteBuilt, standsFor;
    if (want.empty() || !ReadVerified(lib, noteBuilt, standsFor) || noteBuilt != built) return false;
    for (const std::string& part : want)
        if (standsFor.find(part) == std::string::npos) return false;
    return true;
}

bool GameDll_StampOutdated(const GameInfo& game, const char* stamp, const std::filesystem::path& lib)
{
    std::vector<std::string> want = GameDll_ExpectedStamp(game);
    if (want.empty()) return false;   // this program has no stamp for it
    if (!stamp) return true;
    std::string have = stamp;
    bool outdated = false;
    for (const std::string& part : want)
        if (have.find(part) == std::string::npos) outdated = true;
    // an update's newer scripts were found to make this library's code unchanged: it stands for
    // them (tools/build_game_code.py --check), so it isn't built again for nothing
    if (outdated && !lib.empty() && GameDll_StandsFor(lib, have, want)) return false;
    return outdated;
}

bool GameDll_Outdated(const GameInfo& game)
{
    // the library in use, if it is this game's
    auto it = s_loaded.find(s_currentPath);
    if (it == s_loaded.end() || s_currentGame != &game) return false;
    return GameDll_StampOutdated(game, it->second->codeStamp, s_currentPath);
}

uint32_t* GameDll_CallCounts() { return s_current ? s_current->callCounts : nullptr; }

std::filesystem::path GameDll_IconPath(const char* ext)
{
    // the game being played, else a one-game program's game (a window before a game is
    // picked); a program for several games shows its own icon until then
    const GameInfo* game = Game_Current();
    if (!game && kGameCount == 1) game = kGames[0];
    if (!game) return {};
    // next to the library in use (a build with code mods has its own), else the plain game's
    std::error_code ec;
    for (std::filesystem::path lib : { s_currentGame == game ? s_currentPath : std::filesystem::path(), GameDll_Path(*game) })
    {
        if (lib.empty()) continue;
        std::filesystem::path p = lib.replace_extension(ext);
        if (std::filesystem::exists(p, ec)) return p;
    }
    return {};
}
