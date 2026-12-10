// SPDX-License-Identifier: GPL-2.0-only
// Crash reporting: maps host faults back to guest functions and dumps guest state. The
// fault handler, host stack walks and the sampling profilers are in platform/*/crash.cpp.
#include "crash.h"
#include "threads.h"
#include "memory.h"
#include "../log.h"
#include "../crash_report.h"
#include "../cpu/cpu.h"
#include "../platform/platform.h"
#include "../region.h"

#include <algorithm>
#include <atomic>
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
static std::vector<HostFunc> s_hostToGuest;
static std::vector<ModuleNames> s_modules;

void Crash_BuildMap()
{
    if (!Region_Selected()) return;   // (no game: a FIFO recording's playback, gx/fifo_record.h)
    const PPCRegionCode& code = Region_Code();
    for (const PPCFuncMapping* m = code.funcs; m->host; m++) s_hostToGuest.push_back({ (uintptr_t)m->host, m->guest, -1 });
    // the modules' functions too: their code lies between main.dol's in the game's library, so
    // without them a module's frame would show as the main.dol function before it
    auto add = [](const char* name, uint32_t begin, const PPCFuncMapping* funcs, const PPCFuncName* names, uint32_t count) {
        int idx = (int)s_modules.size();
        s_modules.push_back({ name, begin, names, count });
        for (const PPCFuncMapping* m = funcs; m->host; m++) s_hostToGuest.push_back({ (uintptr_t)m->host, m->guest, idx });
    };
    for (uint32_t i = 0; code.relModules && i < code.relModuleCount; i++)
    {
        const PPCRelModule& m = code.relModules[i];
        add(m.name, m.textBegin, m.funcs, m.names, m.nameCount);
    }
    for (uint32_t i = 0; code.modules && i < code.moduleCount; i++)
    {
        const PPCModuleCode& m = code.modules[i];
        add(m.name, m.textBegin, m.funcs, m.names, m.nameCount);
    }
    std::sort(s_hostToGuest.begin(), s_hostToGuest.end());
}

// the recompiled function whose host code holds rip (the nearest one starting before it)
// (nullptr when rip is outside the recompiled code: the program's own code, a system library;
// the last function's code is taken to be under 1 MB)
static const HostFunc* HostFuncAt(uintptr_t rip)
{
    if (s_hostToGuest.empty() || rip > s_hostToGuest.back().host + 0x100000) return nullptr;
    auto it = std::upper_bound(s_hostToGuest.begin(), s_hostToGuest.end(), HostFunc{ rip, 0xFFFFFFFFu, 0 });
    if (it == s_hostToGuest.begin()) return nullptr;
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

uintptr_t Crash_FirstHostFunction() { return s_hostToGuest.empty() ? 0 : s_hostToGuest[0].host; }
uintptr_t Crash_LastHostFunction() { return s_hostToGuest.empty() ? 0 : s_hostToGuest.back().host; }

void Crash_DumpContext(const PPCContext& c)
{
    for (int i = 0; i < 32; i += 4)
        LOG_ERROR("  r{:<2}={:08x} r{:<2}={:08x} r{:<2}={:08x} r{:<2}={:08x}", i, c.r[i], i + 1, c.r[i + 1], i + 2, c.r[i + 2], i + 3, c.r[i + 3]);
    LOG_ERROR("  lr={:08x} ctr={:08x} msr={:08x}", c.lr, c.ctr, c.msr);
}

// ---------------------------------------------------------------- watchdog
extern uint32_t g_framesPresented;

static void WatchdogThread()
{
    uint32_t lastFrames = 0;
    int hangReports = 0;   // watchdog reports in a row without a new frame
    for (;;)
    {
        Platform_SleepMs(3000);
        if (!Crash_GuestThreadKnown()) continue;
        // paused (the menu, its Settings, the window losing focus: cpu.cpp Cpu_PauseIfRequested):
        // no frames is expected then, not a hang; count from the start once the game runs again
        extern std::atomic<bool> g_pauseRequested;
        if (g_pauseRequested.load(std::memory_order_relaxed))
        {
            hangReports = 0;
            lastFrames = g_framesPresented;
            continue;
        }
        // sample a few times where the game thread is: the functions, most frequent first
        // ("fn_8001A2C0 OSWaitForInterrupt x12, ...")
        std::vector<std::pair<std::string, int>> where;
        for (int i = 0; i < 16; i++)
        {
            std::string at = Crash_GuestLabelForHost(Crash_SampleGuestPC());
            auto it = std::find_if(where.begin(), where.end(), [&](const auto& w) { return w.first == at; });
            if (it == where.end()) where.push_back({ at, 1 });
            else it->second++;
            Platform_SleepMs(5);
        }
        std::stable_sort(where.begin(), where.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        std::string s;
        for (const auto& [at, n] : where) s += std::format("{}{} x{}", s.empty() ? "" : ", ", at, n);
        extern uint32_t g_excCount[16];
        extern uint32_t PI_Read32(uint32_t off);
        extern uint32_t g_viFieldCount;
        {
            extern int g_audioPeak;
            static uint32_t lastFields = 0;
            static uint64_t lastQpc = 0;
            uint64_t q = Platform_PerfCounter();
            double secs = lastQpc ? (double)(q - lastQpc) / Platform_PerfFrequency() : 3.0;
            lastQpc = q;
            extern int g_audioUnderruns, g_audioDrops, g_audioRepeats;
            extern uint64_t g_audioFrames;
            static uint64_t lastAudio = 0;
            // frames shown (once per VI field at most: gx/renderer.cpp g_framesShown)
            extern uint32_t g_framesShown;
            static uint32_t lastShown = 0;
            LOG_INFO("status: {:.1f} fps, VI {:.2f} Hz, audio peak {} underruns {} drops {} repeats {} rate {:.0f} Hz", (g_framesShown - lastShown) / secs,
                     (g_viFieldCount - lastFields) / secs, g_audioPeak, g_audioUnderruns, g_audioDrops, g_audioRepeats, (g_audioFrames - lastAudio) / secs);
            g_audioRepeats = 0;
            lastAudio = g_audioFrames;
            // what the game still used of the hardware (native_report.h), every ~30 s
            static int reports = 0;
            void NativeReport_Write();
            if (++reports % 10 == 0) NativeReport_Write();
            g_audioUnderruns = g_audioDrops = 0;
            lastFields = g_viFieldCount;
            lastShown = g_framesShown;
            g_audioPeak = 0;
        }
        // how far game time went since the last look: it stands still while the game waits for a
        // shader (cpu.h Timebase_Freeze), and no frames then is no hang
        static uint64_t lastTb = 0;
        uint64_t tbNow = Timebase_Now();
        bool timeStill = lastTb && tbNow - lastTb < TB_FREQ / 10;
        lastTb = tbNow;
        if (g_framesPresented == lastFrames && timeStill)
            LOG_INFO("watchdog: no new frames, but game time stood still (the game waiting for new shaders)");
        else if (g_framesPresented == lastFrames)
        {
            // (code run by the interpreter shows as the function nearest it in the program:
            // where the interpreter last was says which guest code that is)
            extern volatile uint32_t g_interpPC;
            LOG_INFO("watchdog: no new frames; guest at: {}; interpreter last at {:08x}", s, (uint32_t)g_interpPC);
            // RECOMP_PEEK=<address>[,<address>...]: those guest words too (what a hung game waits on)
            if (const char* peek = getenv("RECOMP_PEEK"))
            {
                std::string words;
                for (const char* p = peek; *p;)
                {
                    char* end;
                    uint32_t a = (uint32_t)strtoul(p, &end, 16);
                    if (end == p) break;
                    if (PhysRangeOk(a & 0x1FFFFFFF, 4)) words += std::format(" [{:08x}]={:08x}", a, Read32(a | 0x80000000));
                    p = *end == ',' ? end + 1 : end;
                }
                LOG_INFO("  peek:{}", words);
            }
            LOG_INFO("  exceptions: ext={} dec={}  PI cause={:08x} mask={:08x}  VI fields={}  curThread={:08x}", g_excCount[4], g_excCount[8],
                     PI_Read32(0), PI_Read32(4), g_viFieldCount, Read32(0x800000E4));
            extern uint16_t VI_Read16(uint32_t off);
            LOG_INFO("  VI: DI0={:04x}{:04x} DI1={:04x}{:04x} DI2={:04x}{:04x} DI3={:04x}{:04x} vtr={:04x} dcr={:04x} beam={}", VI_Read16(0x30), VI_Read16(0x32),
                     VI_Read16(0x34), VI_Read16(0x36), VI_Read16(0x38), VI_Read16(0x3A), VI_Read16(0x3C), VI_Read16(0x3E), VI_Read16(0), VI_Read16(2), VI_Read16(0x2C));
            bool armed; extern uint64_t Dec_Deadline(bool*); uint64_t dl = Dec_Deadline(&armed);
            LOG_INFO("  DEC armed={} remaining={}", armed, (int64_t)(dl - Timebase_Now()));
            extern std::string GX_DebugState();
            LOG_INFO("  GX: {}", GX_DebugState());
            extern std::string DSP_DebugState();
            LOG_INFO("  DSP: {}", DSP_DebugState());
            if (g_curThread)
            {
                const PPCContext& c = g_curThread->ctx;
                std::string bt;
                uint32_t fp = c.r[1];
                for (int i = 0; i < 12 && fp >= 0x80000000 && fp < 0x93600000; i++) { uint32_t nx = Read32(fp); if (nx < 0x80000000 || nx >= 0x93600000) break; bt += std::format("{:08x} ", Read32(nx + 4)); fp = nx; }
                LOG_INFO("  current fiber: lr={:08x} msr={:08x} r1={:08x} r3={:08x} chain: {}", c.lr, c.msr, c.r[1], c.r[3], bt);
                // registers that point at text in RAM (a file name a game keeps trying to
                // open, a message it waits on): up to 48 printable characters each
                std::string texts;
                for (int r = 3; r < 32; r++)
                {
                    uint32_t a = c.r[r];
                    if (a < 0x80000000 || a >= 0x80000000 + MEM1_SIZE - 64) continue;
                    std::string s;
                    for (uint32_t i = 0; i < 48; i++)
                    {
                        uint8_t ch = Read8(a + i);
                        if (!ch) break;
                        if (ch < 0x20 || ch > 0x7E) { s.clear(); break; }
                        s += (char)ch;
                    }
                    if (s.size() >= 4) texts += std::format(" r{}=\"{}\"", r, s);
                }
                if (!texts.empty()) LOG_INFO("  text in registers:{}", texts);
            }
            extern void Crash_DumpThreads();
            Crash_DumpThreads();
            // the second report in a row (about 6 s without a frame): save the game's memory
            // once, to find out offline what it is waiting for (hang_dump/ next to the exe;
            // contains game data, so it is for the player's own bug reports only)
            static bool dumped = false;
            if (++hangReports == 2 && !dumped)
            {
                dumped = true;
                std::filesystem::path dir = Platform_UserDir() / "hang_dump";
                std::error_code ec;
                std::filesystem::create_directories(dir, ec);
                extern bool g_isGameCube;
                bool ok = true;
                if (FILE* f = _wfopen((dir / "mem1.bin").c_str(), L"wb")) { ok &= fwrite(g_base + 0x80000000, 1, MEM1_SIZE, f) == MEM1_SIZE; fclose(f); }
                if (!g_isGameCube)
                    if (FILE* f = _wfopen((dir / "mem2.bin").c_str(), L"wb")) { ok &= fwrite(g_base + 0x90000000, 1, MEM2_SIZE, f) == MEM2_SIZE; fclose(f); }
                LOG_INFO("  {} the game's memory to {}", ok ? "saved" : "could not save", dir.string());
                // and a crash report (crash_report.h; the memory dump stays out of it: game data)
                CrashReport_Write("hang", std::format("no new frame for about 6 seconds; guest at: {}", s));
            }
        }
        else
            hangReports = 0;   // frames again: a later hang counts from the start
        lastFrames = g_framesPresented;
    }
}

// RECOMP_IRQ_STALLS=1: sample where the guest thread is when it has not polled interrupts

void Crash_StartWatchdog()
{
    Crash_StartSamplers();
    std::thread(WatchdogThread).detach();
    // RECOMP_TEST_PAUSE=start,end (seconds): exercises the focus-loss pause without
    // touching window focus
    if (const char* tp = getenv("RECOMP_TEST_PAUSE"))
    {
        int a = 0, b = 0;
        if (sscanf(tp, "%d,%d", &a, &b) == 2 && b > a)
            std::thread([a, b] {
                extern std::atomic<bool> g_pauseRequested;
                Platform_SleepMs(a * 1000);
                g_pauseRequested = true;
                Platform_SleepMs((b - a) * 1000);
                g_pauseRequested = false;
            }).detach();
    }
}

// Walk the OS active thread queue and print each thread with a back-chain trace.
void Crash_DumpThreads()
{
    uint32_t t = Read32(0x800000DC);
    for (int n = 0; t && n < 32; n++)
    {
        uint16_t state = Read16(t + 0x2C8);
        int32_t prio = (int32_t)Read32(t + 0x2D0);
        uint32_t queue = Read32(t + 0x2DC);
        uint32_t sp = Read32(t + 4);
        std::string bt;
        uint32_t fp = sp;
        for (int i = 0; i < 10 && fp >= 0x80000000 && fp < 0x81800000; i++)
        {
            uint32_t next = Read32(fp);
            if (next < 0x80000000 || next >= 0x81800000) break;
            bt += std::format("{:08x} ", Read32(next + 4));
            fp = next;
        }
        LOG_INFO("  thread {:08x} state={} prio={} queue={:08x} sp={:08x} lr-chain: {}", t, state, prio, queue, sp, bt);
        t = Read32(t + 0x2FC);
    }
}
