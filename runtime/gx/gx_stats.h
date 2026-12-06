// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// RECOMP_GX_STATS=1 (or =<file>: also written there, flushed each line): where the GX (graphics) thread's time goes, per step, logged every 300
// shown frames as ms per frame. Each step's time is its own (exclusive): a step that runs
// inside another (a BP write that flushes a batch) is taken out of the outer one, so the
// steps add up to the thread's time. Off (the default), each timer is one check of a bool.
// For comparing the thread's cost with Dolphin's video thread, on the PC and on a phone (the
// log is the same on Android).
#include <chrono>
#include <cstdint>
#include <string>

enum class GxStep : int
{
    Other,       // command parsing, CP / XF register loads, anything not below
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

namespace gxstats
{
extern bool g_on;
extern thread_local bool t_gx;   // this is the GX thread (only it is timed)
void Switch(GxStep to, GxStep& previous);   // charges the time so far to the running step
void Restore(GxStep previous);
void SetShown(bool on);                      // Show graphics statistics (timing on while it is)
std::string Summary();                       // the last numbers, for the screen ("" while off)
void FrameShown();                           // counts a shown frame (any thread)
void Tick();                                 // the GX thread, each loop: logs every 300 frames shown
void Count(int what, uint32_t n);            // 0 draws, 1 batches, 2 vertices, 3 XF uploads,
                                             // 4 command bytes run, 5 FIFO runs, 6 times idle,
                                             // 7 copies into RAM written, 8 waits for them,
                                             // 9 GPU kicks (Gfx_Kick), 10 pipelines made
}

// Times its scope as `step` (and pauses the step it interrupted)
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
