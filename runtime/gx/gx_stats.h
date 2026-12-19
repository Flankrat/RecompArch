// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Show graphics statistics (Config::showGxStats; RECOMP_GX_STATS=1, or =<file> to also write
// them there, flushed per line): what the game and graphics threads do each frame, for finding
// out why a game is slow. As Dolphin's on-screen statistics (VideoCommon/Statistics.cpp "Show
// Statistics": draw calls, primitives, XF/CP/BP loads, display lists, streamed bytes, textures,
// shaders, EFB peeks / pokes, draw dones, tokens; PerformanceMetrics.cpp: frame time and its
// deviation, VPS, speed and max speed), plus where the time goes:
// - the graphics (GX) thread, step by step (GxStep): each step's time is its own (exclusive):
//   a step inside another (a BP write that flushes a batch) is taken out of the outer one, so the
//   steps add up to the thread's time;
// - the game thread: running the game's code, idle until its next event (how it keeps to real
//   time, Dolphin's throttle), waiting for the graphics thread (GameWait).
// Shown under the frame rate every 60 frames (about 2 s), logged every 300 with RECOMP_GX_STATS.
// Off, each timer and counter is one check of a bool.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

// the graphics thread's steps
enum class GxStep : int
{
    Other,       // command parsing, anything not below
    Spin,        // waiting for commands, spinning (uses the core)
    Sleep,       // waiting for commands, asleep (doesn't)
    Lock,        // waiting for the CPU thread to let go of the GP (GX_SyncGPU's lock)
    Copy,        // commands from the CPU's ring into the GP's buffer
    XFLoad,      // transform memory / register loads (not the batch flushes they cause)
    CPLoad,      // CP register loads (vertex formats, array bases)
    FifoEnd,     // after a FIFO run: the breakpoint check, the buffer trimmed
    Decode,      // vertices from the game's format to the host's (VertexLoader_Decode)
    Indices,     // the rest of a draw command: primitives to triangle indices, batching
    Shaders,     // a batch's shader keys and their lookup (or compile)
    XFUpload,    // transform memory to the GPU
    Textures,    // a batch's textures: lookup, decode, upload
    State,       // a batch's constants, blend / depth / sampler state, viewport, scissor
    Submit,      // the draw handed to the graphics API (Gfx_DrawIndexed; not the two below)
    Pipeline,    // Vulkan: the driver making a graphics pipeline (vkCreateGraphicsPipelines)
    GpuWait,     // Vulkan: waiting for the GPU to finish with a submission slot
    BP,          // BP register writes (clears, format changes; not the steps below, or flushes)
    EfbCopy,     // an EFB copy on the GPU (to a texture, and the RAM copy's draw)
    RamWait,     // a copy into RAM: waiting for the GPU to have drawn it (Gfx_MapReadback)
    RamWrite,    // a copy into RAM: encoding it into the game's memory, the texture cache told
    Present,     // showing a frame
    Count
};

// what is counted (any thread), per frame unless noted
enum class GxCount : int
{
    Draws,          // the game's draw commands (Dolphin's "Primitives")
    Batches,        // draws handed to the GPU after joining them (Dolphin's "Draw calls")
    Vertices,
    VertexBytes,    // streamed to the GPU (Dolphin's "Vertex streamed")
    IndexBytes,     // (Dolphin's "Index streamed")
    XFUploads,      // the transform memory sent to the GPU
    CommandBytes,   // FIFO bytes run (not display lists)
    FifoRuns,
    Idles,          // times the graphics thread ran out of commands
    XFLoads, CPLoads, BPLoads,
    DisplayLists,   // (Dolphin's "dlists called")
    EfbCopies,      // to textures and into RAM
    RamCopies,      // the copies into RAM written
    RamWaits,       // the times those waited for the GPU
    Kicks,          // work handed to the GPU early (Gfx_Kick)
    EfbPeeks, EfbPokes,
    DrawDones, Tokens,
    TexturesCreated, TexturesReused,   // new GPU textures, and ones filled again from the pool
    TexturesUploaded,
    ShadersCreated, // (not per frame: in the 60 frames)
    Pipelines,      // Vulkan pipelines made (not per frame: in the 60 frames)
    PipelinesAhead, // of those, made ahead of time on another thread (not per frame)
    UberDraws,      // drawn with the ubershaders while their own pipeline was being made (not per frame)
    SkippedDraws,   // left out while both pipelines were being made (not per frame)
    Count
};

// the game thread's waits
enum class GameWait : int
{
    Idle,       // nothing to do until its next event (Sched_IdleWait: keeping to real time)
    Graphics,   // for the graphics thread to finish (GX_SyncGPU: EFB peeks, recordings...)
    GfxStatus,  // the same, to read the command processor's status or FIFO pointers (CP_Read16)
    GfxXfb,     // the same, to show a frame the game wrote into RAM (Render_PresentRamXFB)
    GfxRing,    // for room in the command ring (the graphics thread behind)
    Count
};

namespace gxstats
{
extern bool g_on;
extern thread_local bool t_gx;   // this is the GX thread (only it is timed step by step)
void SetShown(bool on);          // Show graphics statistics (timing on while it is)
std::string Summary();           // the last numbers, for the screen ("" while off)
void Switch(GxStep to, GxStep& previous);   // charges the time so far to the running step
void Restore(GxStep previous);
void FrameShown();                           // a frame was shown (any thread)
void Tick();                                 // the GX thread, each loop: the numbers every 60 frames
void AddWait(GameWait w, double ms);         // the game thread waited
extern std::atomic<uint64_t> g_counts[(int)GxCount::Count];
inline void Count(GxCount c, uint64_t n = 1)
{
    if (g_on) g_counts[(int)c].fetch_add(n, std::memory_order_relaxed);
}
}

// Times its scope as `step` on the GX thread (and pauses the step it interrupted)
struct GxTimer
{
    GxStep prev;
    bool on;
    explicit GxTimer(GxStep s) : on(gxstats::g_on && gxstats::t_gx)
    {
        if (on) gxstats::Switch(s, prev);
    }
    ~GxTimer()
    {
        if (on) gxstats::Restore(prev);
    }
    GxTimer(const GxTimer&) = delete;
    GxTimer& operator=(const GxTimer&) = delete;
};

// Times a wait of the game thread
struct GameWaitTimer
{
    GameWait what;
    bool on;
    std::chrono::steady_clock::time_point t0;
    explicit GameWaitTimer(GameWait w) : what(w), on(gxstats::g_on)
    {
        if (on) t0 = std::chrono::steady_clock::now();
    }
    ~GameWaitTimer()
    {
        if (on) gxstats::AddWait(what, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    GameWaitTimer(const GameWaitTimer&) = delete;
    GameWaitTimer& operator=(const GameWaitTimer&) = delete;
};
