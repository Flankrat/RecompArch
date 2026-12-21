// SPDX-License-Identifier: GPL-3.0-or-later
// Crash and hang diagnostics: which recompiled guest function a host address is in (crash
// reports), register and OS thread dumps, and the watchdog that logs what the game does when
// it stops making frames.
#include "crash.h"
#include "threads.h"
#include "memory.h"
#include "../log.h"
#include "../crash_report.h"
#include "../cpu/cpu.h"
#include "../platform/platform.h"
#include "../region.h"
#include "../hw/hw.h"
#include "../native_report.h"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <map>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

// A recompiled function's host code: its guest address and whose it is (main.dol, or a module)
struct HostFunc
{
    uintptr_t host;
    uint32_t guest;   // main.dol: its address; a module: the address it was recompiled at
    int module;       // -1: main.dol, else an index into s_modules
    bool operator<(const HostFunc& o) const { return host < o.host; }
};
// a module's functions as the release has them (its names by the same addresses)
struct ModuleNames
{
    const char* name;
    uint32_t textBegin;
    const PPCFuncName* names;
    uint32_t count;
};
static std::vector<HostFunc> s_functionByHostAddress;
static std::vector<ModuleNames> s_modules;

void Crash_BuildMap()
{
    // (FIFO playback runs no game code: no release is selected)
    if (!Region_Selected()) return;
    s_functionByHostAddress.clear();
    s_modules.clear();
    const PPCRegionCode& code = Region_Code();
    // main.dol's functions
    for (const PPCFuncMapping* m = code.funcs; m && m->host; m++)
        s_functionByHostAddress.push_back({ (uintptr_t)m->host, m->guest, -1 });
    // each module's, under its index in s_modules
    auto addModule = [&](const char* name, uint32_t textBegin, const PPCFuncName* names, uint32_t count,
                         const PPCFuncMapping* funcs) {
        const int index = (int)s_modules.size();
        s_modules.push_back({ name, textBegin, names, count });
        for (const PPCFuncMapping* m = funcs; m && m->host; m++)
            s_functionByHostAddress.push_back({ (uintptr_t)m->host, m->guest, index });
    };
    for (uint32_t i = 0; i < code.relModuleCount; i++)
    {
        const PPCRelModule& r = code.relModules[i];
        addModule(r.name, r.textBegin, r.names, r.nameCount, r.funcs);
    }
    for (uint32_t i = 0; i < code.moduleCount; i++)
    {
        const PPCModuleCode& m = code.modules[i];
        addModule(m.name, m.textBegin, m.names, m.nameCount, m.funcs);
    }
    std::sort(s_functionByHostAddress.begin(), s_functionByHostAddress.end());
}

// the recompiled function whose host code holds rip (the nearest one starting before it)
// (nullptr when rip is outside the recompiled code: the program's own code, a system library;
// the last function's code is taken to be under 1 MB)
static const HostFunc* HostFuncAt(uintptr_t rip)
{
    if (s_functionByHostAddress.empty() || rip > s_functionByHostAddress.back().host + 0x100000) return nullptr;
    auto it = std::upper_bound(s_functionByHostAddress.begin(), s_functionByHostAddress.end(), HostFunc{ rip, 0xFFFFFFFFu, 0 });
    if (it == s_functionByHostAddress.begin()) return nullptr;
    return &*--it;
}

uint32_t Crash_GuestFunctionForHost(uintptr_t rip)
{
    const HostFunc* f = HostFuncAt(rip);
    // (a module's function: its recompiled-at address would mislead; Crash_GuestLabelForHost
    // names it)
    return f && f->module < 0 ? f->guest : 0;
}

std::string Crash_GuestLabelForHost(uintptr_t rip)
{
    const HostFunc* f = HostFuncAt(rip);
    if (!f) return "(program code)";
    if (f->module < 0)
    {
        const PPCRegionCode& code = Region_Code();
        std::string name = Cpu_NameLabel(code.funcNames, code.funcNameCount, f->guest);
        return name.empty() ? std::format("fn_{:08X}", f->guest) : std::format("fn_{:08X} {}", f->guest, name);
    }
    const ModuleNames& m = s_modules[f->module];
    std::string name = Cpu_NameLabel(m.names, m.count, f->guest);
    return name.empty() ? std::format("{}+0x{:x}", m.name, f->guest - m.textBegin) : std::format("{}: {}", m.name, name);
}

uintptr_t Crash_FirstHostFunction() { return s_functionByHostAddress.empty() ? 0 : s_functionByHostAddress[0].host; }
uintptr_t Crash_LastHostFunction() { return s_functionByHostAddress.empty() ? 0 : s_functionByHostAddress.back().host; }

void Crash_DumpContext(const PPCContext& ctx)
{
    // the GPRs four to a line, then the branch and machine state registers
    for (int i = 0; i < 32; i += 4)
        LOG_ERROR("  r{:<2} {:08x}  r{:<2} {:08x}  r{:<2} {:08x}  r{:<2} {:08x}", i, ctx.r[i], i + 1, ctx.r[i + 1], i + 2,
                  ctx.r[i + 2], i + 3, ctx.r[i + 3]);
    LOG_ERROR("  lr  {:08x}  ctr {:08x}  msr {:08x}", ctx.lr, ctx.ctr, ctx.msr);
}

// ------------------------------------------------------------- the hang watchdog
// Every 3 seconds: a status line (frame rate, VI, audio). When no frame came since the last
// one, what the game thread is doing (sampled), its registers and the OS's threads; on the
// second such report in a row, a dump of the game's memory and a "hang" crash report.
extern uint32_t g_framesPresented;   // gx/renderer.cpp: frames presented so far

extern uint32_t g_framesShown;                 // gx/renderer.cpp: frames the screen showed
extern uint32_t g_viFieldCount;                // hw/vi.cpp
extern int g_audioPeak, g_audioUnderruns, g_audioDrops, g_audioRepeats;   // platform audio output
extern uint64_t g_audioFrames;
extern volatile uint32_t g_interpPC;           // cpu/interpreter.cpp: the interpreter's last pc
extern uint64_t g_excCount[16];                // kernel/threads.cpp: exceptions taken, by number
extern std::atomic<bool> g_pauseRequested;     // cpu/cpu.cpp: the game is held
std::string GX_DebugState();                   // gx/gx_fifo.cpp
std::string DSP_DebugState();                  // hw/dsp.cpp
std::string IPC_DebugState();                  // hw/hollywood.cpp (Wii)
std::string IOS_DebugState();                  // ios/ios.cpp (Wii)

// A guest address the watchdog may read: MEM1 or MEM2 in the cached mirror
static bool WatchReadable(uint32_t a, uint32_t len = 4)
{
    return (a >= 0x80000000u && (uint64_t)a + len <= 0x80000000ull + MEM1_SIZE) ||
           (a >= 0x90000000u && (uint64_t)a + len <= 0x90000000ull + MEM2_SIZE);
}

// Where the game thread is: 16 samples 5 ms apart, the places by how often they came up
static std::string SampleGuest()
{
    std::map<std::string, int> hits;
    for (int i = 0; i < 16; i++)
    {
        hits[Crash_GuestLabelForHost(Crash_SampleGuestPC())]++;
        Platform_SleepMs(5);
    }
    std::vector<std::pair<int, std::string>> byCount;
    for (auto& [label, n] : hits) byCount.push_back({ n, label });
    std::sort(byCount.begin(), byCount.end(), [](auto& a, auto& b) { return a.first > b.first; });
    std::string out;
    for (auto& [n, label] : byCount) out += std::format("{}{} x{}", out.empty() ? "" : ", ", label, n);
    return out;
}

// Everything about the stuck game thread, to the log
static void LogStuckState(const std::string& samples)
{
    LOG_WARN("watchdog: no new frame; the game thread is in: {}", samples);
    LOG_WARN("watchdog: interpreter last at {:08x}", (uint32_t)g_interpPC);
    // the words at the addresses RECOMP_PEEK lists (hex, comma-separated)
    if (const char* peek = getenv("RECOMP_PEEK"))
    {
        std::string list = peek, words;
        for (size_t at = 0; at < list.size();)
        {
            size_t comma = list.find(',', at);
            if (comma == std::string::npos) comma = list.size();
            const uint32_t a = (uint32_t)strtoul(list.substr(at, comma - at).c_str(), nullptr, 16);
            words += WatchReadable(a) ? std::format(" {:08x}={:08x}", a, Read32(a)) : std::format(" {:08x}=(unreadable)", a);
            at = comma + 1;
        }
        LOG_WARN("watchdog: peek{}", words);
    }
    LOG_WARN("watchdog: external interrupts {}, decrementer {}; PI cause {:08x} mask {:08x}; VI fields {}; OS thread {:08x}",
             g_excCount[EXC_EXTERNAL], g_excCount[EXC_DECREMENTER], PI_Read32(0), PI_Read32(4), g_viFieldCount,
             Read32(0x800000E4));
    // the VI's display registers
    std::string vi;
    for (uint32_t off = 0x30; off <= 0x3E; off += 2) vi += std::format(" {:02x}:{:04x}", off, VI_Read16(off));
    LOG_WARN("watchdog: VI 00:{:04x} 02:{:04x} 2c:{:04x}{}", VI_Read16(0), VI_Read16(2), VI_Read16(0x2C), vi);
    bool armed = false;
    const uint64_t decAt = Dec_Deadline(&armed), now = Timebase_Now();
    LOG_WARN("watchdog: decrementer {}", armed ? std::format("due in {} ticks", (int64_t)(decAt - now)) : std::string("not armed"));
    LOG_WARN("watchdog: graphics {}", GX_DebugState());
    LOG_WARN("watchdog: DSP {}", DSP_DebugState());
    if (!g_isGameCube) LOG_WARN("watchdog: IPC {}; IOS {}", IPC_DebugState(), IOS_DebugState());
    if (GuestThread* t = g_curThread)
    {
        // its registers (read while it runs: a snapshot, not exact) and its stack's back chain
        const PPCContext& c = t->ctx;
        std::string chain;
        uint32_t sp = c.r[1];
        for (int i = 0; i < 12 && sp >= 0x80000000u && sp <= 0x935FFFFFu && WatchReadable(sp, 8); i++)
        {
            const uint32_t back = Read32(sp);
            if (!WatchReadable(back, 8) || back <= sp) break;
            chain += std::format(" {:08x}", Read32(back + 4));
            sp = back;
        }
        LOG_WARN("watchdog: guest thread lr {:08x} msr {:08x} r1 {:08x} r3 {:08x}; called from:{}", c.lr, c.msr, c.r[1], c.r[3],
                 chain.empty() ? " (no frames)" : chain);
        // registers that point at text in MEM1 (a name or message the game was working on)
        for (int r = 3; r < 32; r++)
        {
            const uint32_t a = c.r[r];
            if (a < 0x80000000u || a >= 0x80000000u + MEM1_SIZE - 64) continue;
            std::string text;
            for (uint32_t k = 0; k < 48; k++)
            {
                const uint8_t ch = Read8(a + k);
                if (ch < 0x20 || ch > 0x7E) break;
                text += (char)ch;
            }
            if (text.size() >= 4) LOG_WARN("watchdog: r{} -> \"{}\"", r, text);
        }
    }
    Crash_DumpThreads();
}

// Writes MEM1 (and the Wii's MEM2) under hang_dump/ for a closer look, and logs where
static void DumpMemory()
{
    std::error_code ec;
    const std::filesystem::path dir = Platform_UserDir() / "hang_dump";
    std::filesystem::create_directories(dir, ec);
    auto write = [&](const char* file, uint32_t addr, uint32_t size) {
        const std::filesystem::path path = dir / file;
        FILE* f = nullptr;
        bool ok = fopen_s(&f, path.string().c_str(), "wb") == 0 && f;
        if (ok)
        {
            ok = fwrite(GuestPtr(addr), 1, size, f) == size;
            fclose(f);
        }
        if (ok) LOG_WARN("watchdog: game memory written to {}", path.string());
        else LOG_WARN("watchdog: could not write {}", path.string());
    };
    write("mem1.bin", 0x80000000u, MEM1_SIZE);
    if (!g_isGameCube) write("mem2.bin", 0x90000000u, MEM2_SIZE);
}

static void StallMonitor()
{
    Thread_SetName("Watchdog");
    uint32_t lastPresented = g_framesPresented, lastShown = g_framesShown, priorFieldCount = g_viFieldCount;
    uint64_t lastAudioFrames = g_audioFrames, lastTb = 0, lastMs = Platform_TickMs();
    // (no look yet: nothing to compare guest time with, Crash_JudgeFramelessLook)
    bool looked = false;
    int frameless = 0;      // reports in a row with no new frame
    bool dumped = false;    // (the memory dump and hang report: once per run)
    uint32_t reports = 0;
    for (;;)
    {
        Platform_SleepMs(3000);
        // nothing to look at until the samplers have found the game thread
        if (!Crash_GuestThreadKnown()) continue;
        const uint64_t ms = Platform_TickMs(), tb = Timebase_Now();
        const double secs = std::max<uint64_t>(ms - lastMs, 1) / 1000.0;
        if (g_pauseRequested)
        {
            // held on purpose: nothing to report, and no hang either
            frameless = 0;
            lastPresented = g_framesPresented, lastShown = g_framesShown, priorFieldCount = g_viFieldCount;
            lastAudioFrames = g_audioFrames, lastTb = tb, lastMs = ms;
            looked = true;   // (the guest time to compare the next look with)
            continue;
        }
        const std::string samples = SampleGuest();
        // the status line, then its counters start again. Its start, "status: <rate> fps", is
        // read by the hub (ui/hub_game.cpp) for its frame rate display: keep that part as it is
        LOG_INFO("status: {:.1f} fps; video interface {:.1f} fields/s; audio out {:.0f} frames/s, peak {}, {} underruns, "
                 "{} dropped, {} repeated",
                 (g_framesShown - lastShown) / secs, (g_viFieldCount - priorFieldCount) / secs,
                 (g_audioFrames - lastAudioFrames) / secs, g_audioPeak, g_audioUnderruns, g_audioDrops, g_audioRepeats);
        g_audioPeak = 0, g_audioUnderruns = 0, g_audioDrops = 0, g_audioRepeats = 0;
        if (++reports % 10 == 0) NativeReport_Write();
        if (g_framesPresented == lastPresented)
        {
            if (Crash_JudgeFramelessLook(looked, lastTb, tb, TB_FREQ) == WatchdogLook::TimeStoodStill)
                // guest time hardly moved: the game waits on purpose (shaders compiling)
                LOG_INFO("watchdog: no new frame, but guest time stood still (waiting for the host, e.g. shaders)");
            else
            {
                LogStuckState(samples);
                if (++frameless >= 2 && !dumped)
                {
                    dumped = true;
                    DumpMemory();
                    CrashReport_Write("hang", "no new frame for several seconds; the game thread was in: " + samples);
                }
            }
        }
        else
            frameless = 0;
        // this look becomes the reference for the next one
        looked = true;
        lastMs = ms;
        lastTb = tb;
        lastAudioFrames = g_audioFrames;
        priorFieldCount = g_viFieldCount;
        lastShown = g_framesShown;
        lastPresented = g_framesPresented;
    }
}


void Crash_StartWatchdog()
{
    Crash_StartSamplers();
    std::thread watchdog(StallMonitor);
    watchdog.detach();
    // Test aid: RECOMP_TEST_PAUSE="start,end" holds the game from second start to second end
    const char* const pauseWindow = getenv("RECOMP_TEST_PAUSE");
    if (!pauseWindow) return;
    char* afterStart = nullptr;
    const long startSecond = strtol(pauseWindow, &afterStart, 10);
    if (afterStart == pauseWindow || *afterStart != ',') return;
    char* afterEnd = nullptr;
    const long endSecond = strtol(afterStart + 1, &afterEnd, 10);
    if (afterEnd == afterStart + 1 || startSecond < 0 || endSecond <= startSecond) return;
    std::thread pauser([startSecond, endSecond] {
        Platform_SleepMs((uint32_t)(startSecond * 1000));
        g_pauseRequested = true;
        Platform_SleepMs((uint32_t)((endSecond - startSecond) * 1000));
        g_pauseRequested = false;
    });
    pauser.detach();
}

void Crash_DumpThreads()
{
    // a guest address whose 8 bytes from there lie in main memory (cached mirror)
    auto inMem1 = [](uint32_t address) {
        return address >= 0x80000000u && (uint64_t)address + 8 <= 0x80000000ull + MEM1_SIZE;
    };
    // the OS chains its active threads: the head word, then each thread's link to the next
    constexpr uint32_t activeThreadChainHead = 0x800000DC, nextLinkOffset = 0x2FC;
    uint32_t t = Read32(activeThreadChainHead);
    for (int turn = 0; turn < 32 && t != 0 && inMem1(t) && inMem1(t + nextLinkOffset); turn++)
    {
        std::string chain;
        uint32_t sp = Read32(t + 4);
        for (int i = 0; i < 10 && inMem1(sp); i++)
        {
            const uint32_t back = Read32(sp);
            if (!inMem1(back)) break;
            chain += std::format(" {:08x}", Read32(back + 4));
            sp = back;
        }
        LOG_INFO("OS thread {:08x}: state {}, priority {}, waiting in {:08x}, sp {:08x}, called from:{}", t, Read16(t + 0x2C8),
                 (int32_t)Read32(t + 0x2D0), Read32(t + 0x2DC), Read32(t + 4), chain.empty() ? " (no frames)" : chain);
        t = Read32(t + 0x2FC);
    }
}
