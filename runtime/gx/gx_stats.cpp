// SPDX-License-Identifier: GPL-2.0-or-later
// Show graphics statistics (gx_stats.h): the graphics thread's time per step, the game thread's
// waits, frame times, speed and Dolphin's per-frame counters, put together every 60 shown frames
// (300 for the log) by the graphics thread (Tick).
#include "gx_stats.h"
#include "../cpu/cpu.h"
#include "../log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <mutex>
#include <string>

extern uint32_t g_viFieldCount;   // hw/vi.cpp: VI fields (the screen's refreshes) so far

namespace gxstats
{
// RECOMP_GX_STATS: on from the start, logged (and =<file>: written there too)
static const bool s_env = [] {
    const char* e = getenv("RECOMP_GX_STATS");
    return e && *e && *e != '0';
}();
bool g_on = s_env;
thread_local bool t_gx = false;
std::atomic<uint64_t> g_counts[(int)GxCount::Count];

namespace
{
using Clock = std::chrono::steady_clock;
double Ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

bool s_shown = false;   // Show graphics statistics (else only RECOMP_GX_STATS)
std::mutex s_summaryLock;
std::string s_summary;

// the graphics thread's steps (its own: no lock)
GxStep s_cur = GxStep::Other;
Clock::time_point s_since = Clock::now();
double s_ms[(int)GxStep::Count] = {};
const char* const kStepNames[] = { "other", "spin", "sleep", "lock", "copy", "xfload", "cpload", "fifoend", "decode", "indices", "shaders",
                                   "xf", "textures", "state", "submit", "pipeline", "gpuwait", "bp", "efbcopy", "ramwait", "ramwrite",
                                   "present" };
static_assert(std::size(kStepNames) == (size_t)GxStep::Count);

// the game thread's waits (ms, added from that thread)
std::atomic<double> s_waitMs[(int)GameWait::Count];

// frames shown (whichever thread shows them) and the time between them
std::mutex s_frameLock;
uint32_t s_frames = 0;
Clock::time_point s_lastFrame;
double s_dtSum = 0, s_dtSq = 0, s_dtMax = 0;
uint32_t s_dtCount = 0;

// the window the numbers are over
uint32_t s_framesAtWindow = 0;
Clock::time_point s_windowStart = Clock::now();
uint64_t s_tbAtWindow = 0;
uint32_t s_viAtWindow = 0;

void Charge()
{
    Clock::time_point now = Clock::now();
    s_ms[(int)s_cur] += Ms(now - s_since);
    s_since = now;
}

uint64_t Take(GxCount c) { return g_counts[(int)c].exchange(0, std::memory_order_relaxed); }
}   // namespace

void SetShown(bool on)
{
    s_shown = on;
    g_on = s_env || on;
    if (!on)
    {
        std::lock_guard lk(s_summaryLock);
        s_summary.clear();
    }
}

std::string Summary()
{
    if (!s_shown) return "";
    std::lock_guard lk(s_summaryLock);
    return s_summary;
}

void Switch(GxStep to, GxStep& previous)
{
    Charge();
    previous = s_cur;
    s_cur = to;
}

void Restore(GxStep previous)
{
    Charge();
    s_cur = previous;
}

void AddWait(GameWait w, double ms)
{
    std::atomic<double>& a = s_waitMs[(int)w];
    double v = a.load(std::memory_order_relaxed);
    while (!a.compare_exchange_weak(v, v + ms, std::memory_order_relaxed)) {}
}

void FrameShown()
{
    if (!g_on) return;
    std::lock_guard lk(s_frameLock);
    Clock::time_point now = Clock::now();
    if (s_frames && s_lastFrame != Clock::time_point{})
    {
        double dt = Ms(now - s_lastFrame);
        s_dtSum += dt;
        s_dtSq += dt * dt;
        s_dtMax = std::max(s_dtMax, dt);
        s_dtCount++;
    }
    s_lastFrame = now;
    s_frames++;
}

void Tick()
{
    if (!g_on) return;
    uint32_t frames;
    double dtSum, dtSq, dtMax;
    uint32_t dtCount;
    {
        std::lock_guard lk(s_frameLock);
        frames = s_frames - s_framesAtWindow;
        // every 300 frames in the log; every 60 while shown on screen (about two seconds)
        if (frames < (s_shown ? 60u : 300u)) return;
        s_framesAtWindow = s_frames;
        dtSum = s_dtSum, dtSq = s_dtSq, dtMax = s_dtMax, dtCount = s_dtCount;
        s_dtSum = s_dtSq = s_dtMax = 0;
        s_dtCount = 0;
    }
    Charge();
    const double n = frames;
    Clock::time_point now = Clock::now();
    double wallMs = Ms(now - s_windowStart);
    s_windowStart = now;
    uint64_t tb = Timebase_Now();
    double emuMs = s_tbAtWindow ? (double)(tb - s_tbAtWindow) * 1000.0 / (double)TB_FREQ : 0;
    s_tbAtWindow = tb;
    uint32_t vi = g_viFieldCount;
    uint32_t fields = vi - s_viAtWindow;
    s_viAtWindow = vi;
    uint64_t c[(int)GxCount::Count];
    for (int i = 0; i < (int)GxCount::Count; i++) c[i] = Take((GxCount)i);
    double wait[(int)GameWait::Count];
    for (int i = 0; i < (int)GameWait::Count; i++) wait[i] = s_waitMs[i].exchange(0, std::memory_order_relaxed);
    auto per = [&](GxCount k) { return (uint64_t)std::llround((double)c[(int)k] / n); };

    // frame time and its deviation (Dolphin's "dt" and "±"), VPS, speed: emulated time over real
    // time, max speed: emulated time over the time the game thread wasn't idle (Dolphin's: over
    // the time not spent throttling)
    double dtAvg = dtCount ? dtSum / dtCount : 0;
    double dtDev = dtCount ? std::sqrt(std::max(0.0, dtSq / dtCount - dtAvg * dtAvg)) : 0;
    double speed = wallMs > 0 ? emuMs / wallMs * 100 : 0;
    double work = wallMs - wait[(int)GameWait::Idle];
    double maxSpeed = work > 0 ? emuMs / work * 100 : 0;
    // the game thread: what of the frame it ran the game (and its hardware), and its waits
    double gfxStatus = wait[(int)GameWait::GfxStatus] / n, gfxXfb = wait[(int)GameWait::GfxXfb] / n, gfxRing = wait[(int)GameWait::GfxRing] / n;
    double gameIdle = wait[(int)GameWait::Idle] / n, gameGfx = wait[(int)GameWait::Graphics] / n + gfxStatus + gfxXfb + gfxRing;
    double gameRun = std::max(0.0, wallMs / n - gameIdle - gameGfx);
    // the graphics thread: on the core (sleeping and the lock left out), the GPU waits in it
    double busy = 0;
    for (int i = 0; i < (int)GxStep::Count; i++)
        if (i != (int)GxStep::Sleep && i != (int)GxStep::Lock) busy += s_ms[i];
    double gpuWait = s_ms[(int)GxStep::RamWait] + s_ms[(int)GxStep::GpuWait];
    // its four longest steps (the waits are in the line above)
    int order[(int)GxStep::Count];
    for (int i = 0; i < (int)GxStep::Count; i++) order[i] = i;
    std::sort(order, order + (int)GxStep::Count, [](int a, int b) { return s_ms[a] > s_ms[b]; });
    std::string top;
    for (int i = 0, shownSteps = 0; i < (int)GxStep::Count && shownSteps < 4; i++)
    {
        int k = order[i];
        if (k == (int)GxStep::Sleep || k == (int)GxStep::Lock || k == (int)GxStep::RamWait || k == (int)GxStep::GpuWait) continue;
        top += std::format("{}{} {:.1f}", shownSteps ? ", " : "", kStepNames[k], s_ms[k] / n);
        shownSteps++;
    }

    std::string screen = std::format(
        "Frame time {:.1f} ms +/-{:.1f} (max {:.0f}) | VPS {:.0f} | Speed {:.0f}% (max {:.0f}%)\n"
        "Game thread: running {:.1f} ms/frame, idle {:.1f}, waiting for graphics {:.1f} (status reads {:.1f}, RAM frames {:.1f}, full queue {:.1f})\n"
        "Graphics thread: {:.1f} ms/frame ({:.1f} of it waiting for the GPU)\n"
        "  {}\n"
        "Draws {} in {} batches | {}k vertices ({} KB) | indices {} KB\n"
        "Loads: XF {} CP {} BP {} | display lists {} | XF uploads {}\n"
        "EFB: copies {} ({} into RAM, {} waits) | peeks {} pokes {} | draw dones {} tokens {}\n"
        "Textures created {} reused {} uploaded {} | new shaders {} pipelines {} ({} ahead) | ubershader draws {} skipped {}",
        dtAvg, dtDev, dtMax, fields * 1000.0 / wallMs, speed, maxSpeed,
        gameRun, gameIdle, gameGfx, gfxStatus, gfxXfb, gfxRing,
        busy / n, gpuWait / n, top,
        per(GxCount::Draws), per(GxCount::Batches), (per(GxCount::Vertices) + 500) / 1000, per(GxCount::VertexBytes) / 1024,
        per(GxCount::IndexBytes) / 1024,
        per(GxCount::XFLoads), per(GxCount::CPLoads), per(GxCount::BPLoads), per(GxCount::DisplayLists), per(GxCount::XFUploads),
        per(GxCount::EfbCopies), per(GxCount::RamCopies), per(GxCount::RamWaits), per(GxCount::EfbPeeks), per(GxCount::EfbPokes),
        per(GxCount::DrawDones), per(GxCount::Tokens),
        per(GxCount::TexturesCreated), per(GxCount::TexturesReused), per(GxCount::TexturesUploaded), c[(int)GxCount::ShadersCreated], c[(int)GxCount::Pipelines],
        c[(int)GxCount::PipelinesAhead], c[(int)GxCount::UberDraws], c[(int)GxCount::SkippedDraws]);
    {
        std::lock_guard lk(s_summaryLock);
        s_summary = screen;
    }

    // the log / file: every step and count, one line
    if (s_env)
    {
        std::string steps;
        for (int i = 0; i < (int)GxStep::Count; i++) steps += std::format(" {} {:.3f}", kStepNames[i], s_ms[i] / n);
        std::string text = std::format("GX stats per frame (ms): graphics on the core {:.2f} |{} | game running {:.2f} idle {:.2f} "
                                       "waiting for graphics {:.2f} | {} | command bytes {} fifo runs {} idles {} kicks {}",
                                       busy / n, steps, gameRun, gameIdle, gameGfx, std::string(screen.begin(), screen.end()),
                                       per(GxCount::CommandBytes), per(GxCount::FifoRuns), per(GxCount::Idles), per(GxCount::Kicks));
        std::replace(text.begin(), text.end(), '\n', ' ');
        LOG_INFO("{}", text);
        // RECOMP_GX_STATS=<file>: there too, flushed (a killed program loses the log's last lines)
        static FILE* f = [] {
            const char* e = getenv("RECOMP_GX_STATS");
            return e && std::string(e).size() > 1 ? fopen(e, "w") : nullptr;
        }();
        if (f)
        {
            fprintf(f, "%s\n", text.c_str());
            fflush(f);
        }
    }
    for (double& v : s_ms) v = 0;
}
}   // namespace gxstats
