// SPDX-License-Identifier: GPL-2.0-only
// The GX thread's time per step (gx_stats.h). Only the GX thread times steps (with the GPU
// thread off, the CPU thread runs GX and its time is counted the same way).
#include "gx_stats.h"
#include "../log.h"

#include <format>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace gxstats
{
static const bool s_env = [] {
    const char* e = getenv("RECOMP_GX_STATS");
    return e && *e && *e != '0';
}();
bool g_on = s_env;
static bool s_shown = false;
static std::mutex s_summaryLock;
static std::string s_summary;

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

thread_local bool t_gx = false;

namespace
{
using Clock = std::chrono::steady_clock;
GxStep s_cur = GxStep::Other;
Clock::time_point s_since = Clock::now();
double s_ms[(int)GxStep::Count] = {};
uint64_t s_counts[11] = {};
std::atomic<uint32_t> s_framesShown{ 0 };   // frames shown (by whichever thread shows them)
uint32_t s_shownAtLog = 0;
const char* const kNames[] = { "other", "spin", "sleep", "lock", "copy", "xfload", "cpload", "fifoend", "decode", "indices", "shaders", "xf", "textures",
                               "state", "submit", "pipeline", "gpuwait", "bp", "efbcopy", "ramwait", "ramwrite", "present" };

void Charge()
{
    Clock::time_point now = Clock::now();
    s_ms[(int)s_cur] += std::chrono::duration<double, std::milli>(now - s_since).count();
    s_since = now;
}
}   // namespace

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

void Count(int what, uint32_t n)
{
    if (g_on && t_gx) s_counts[what] += n;
}

void FrameShown()
{
    if (g_on) s_framesShown++;
}

void Tick()
{
    if (!g_on) return;
    uint32_t shown = s_framesShown.load(std::memory_order_relaxed);
    int s_frames = (int)(shown - s_shownAtLog);
    // every 300 frames in the log; every 60 while shown on screen (about two seconds)
    if (s_frames < (s_shown ? 60 : 300)) return;
    s_shownAtLog = shown;
    Charge();
    double busy = 0;
    for (int i = 0; i < (int)GxStep::Count; i++)
        if (i != (int)GxStep::Sleep && i != (int)GxStep::Lock) busy += s_ms[i];
    std::string line;
    for (int i = 0; i < (int)GxStep::Count; i++)
        line += std::string(" ") + kNames[i] + " " + std::to_string(s_ms[i] / s_frames).substr(0, 5);
    std::string text = std::format("GX stats per frame (ms): on the core {:.2f} |{} | draws {} batches {} vertices {} xf uploads {}"
                                   " | bytes {} fifo runs {} idle {} | ram copies {} in {} waits, kicks {}, pipelines {}",
                                   busy / s_frames, line, s_counts[0] / s_frames, s_counts[1] / s_frames, s_counts[2] / s_frames,
                                   s_counts[3] / s_frames, s_counts[4] / s_frames, s_counts[5] / s_frames, s_counts[6] / s_frames,
                                   s_counts[7] / s_frames, s_counts[8] / s_frames, s_counts[9] / s_frames, s_counts[10]);
    if (s_env) LOG_INFO("{}", text);
    {
        // for the screen: the thread's time per frame (waits for the GPU's EFB copies included, the
        // part after "of it"), and the load the game sends
        // and the four steps that took longest (what to make faster)
        int order[(int)GxStep::Count];
        for (int i = 0; i < (int)GxStep::Count; i++) order[i] = i;
        std::sort(order, order + (int)GxStep::Count, [](int a, int b) { return s_ms[a] > s_ms[b]; });
        std::string top;
        for (int i = 0, n = 0; i < (int)GxStep::Count && n < 4; i++)
        {
            int k = order[i];
            if (k == (int)GxStep::Sleep || k == (int)GxStep::Lock || k == (int)GxStep::RamWait || k == (int)GxStep::GpuWait) continue;
            top += std::format("{}{} {:.1f}", n ? ", " : "", kNames[k], s_ms[k] / s_frames);
            n++;
        }
        std::lock_guard lk(s_summaryLock);
        // (waiting for the GPU: for EFB copies into RAM, and for a submission slot on Vulkan; new
        // pipelines: made by the driver in these frames, all of them, not per frame)
        double wait = s_ms[(int)GxStep::RamWait] + s_ms[(int)GxStep::GpuWait];
        std::string pipes = s_counts[10] ? std::format(", {} new pipelines", s_counts[10]) : std::string();
        s_summary = std::format("Graphics thread: {:.1f} ms/frame ({:.1f} of it waiting for the GPU)\n{} draws, {}k vertices{}\n{}",
                                busy / s_frames, wait / s_frames, s_counts[0] / s_frames,
                                (s_counts[2] / s_frames + 500) / 1000, pipes, top);
    }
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
    for (double& v : s_ms) v = 0;
    for (uint64_t& v : s_counts) v = 0;
}
}   // namespace gxstats
