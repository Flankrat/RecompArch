// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// What a game needs beyond the defaults, as the Dolphin emulator's per-game settings say
// (runtime/dolphin_game_flags.inc, made by tools/dolphin_flags.py). Logged at start-up, so a
// crash report shows which of these hardware corners the game is known to use; single-core
// (graphics on the CPU thread) and EFB copies to RAM (gx/renderer.cpp EFBCopyToRam) are
// acted on.
#include <cstdint>
#include <string>

enum : uint32_t
{
    DF_SINGLE_CORE = 1u << 0,            // CPU and GPU in step (Dolphin: CPUThread = False)
    DF_MMU = 1u << 1,                    // real MMU page faults
    DF_FPRF = 1u << 2,                   // FPSCR FPRF result flags
    DF_DSP_LLE = 1u << 3,                // Dolphin's DSP HLE isn't enough (unusual ucode)
    DF_DIV_BY_ZERO = 1u << 4,            // floating-point divide-by-zero exceptions
    DF_ACCURATE_NANS = 1u << 5,          // exact NaN results
    // Core SyncOnSkipIdle = False: the CPU doesn't wait for the GPU when the game idles (Dolphin's
    // CoreTiming::Idle FlushGpu, on by default there). Ours never does (kernel/scheduler.cpp
    // Sched_IdleWait), for every game: nothing to act on. (The name is older than that finding.)
    DF_NO_IDLE_SKIP = 1u << 6,
    DF_PAGETABLE_CHANGES = 1u << 7,      // page table mappings change at run time
    DF_EFB_ACCESS = 1u << 8,             // CPU reads/writes EFB pixels
    DF_EFB_COPY_TO_RAM = 1u << 9,        // EFB copies must be written to RAM
    DF_XFB_TO_RAM = 1u << 10,            // the XFB must be written to RAM
    DF_NO_DEFER_EFB_COPIES = 1u << 11,   // EFB copies in RAM at once
    DF_EFB_FORMAT_CHANGES = 1u << 12,    // EFB pixel format changes matter
    DF_BBOX = 1u << 13,                  // bounding box registers
    DF_PERF_QUERIES = 1u << 14,          // PE performance counters
    DF_ARBITRARY_MIPMAPS = 1u << 15,     // mipmaps drawn by hand: detect them (Enhancements ArbitraryMipmapDetection)
    DF_NO_SCALED_EFB_COPY = 1u << 16,    // EFB copies at native resolution (Hacks EFBScaledCopy = False)
    DF_VERTEX_ROUNDING = 1u << 17,       // 2D vertices on whole native pixels (Hacks VertexRounding: gx/renderer.cpp)
    DF_NO_FORCED_FILTERING = 1u << 18,   // the forced texture filtering setting is off for it (ForceTextureFiltering = 0)
    DF_LOW_DCBZ = 1u << 19,              // dcbz into 0x80000000-0x80007FFF skipped (Core LowDCBZHack: cpu/cpu.h g_lowDcbz)
    DF_PAL60 = 1u << 20,                 // a PAL Wii set to PAL60 (60 Hz) for it (Core PAL60)
    DF_NO_PROGRESSIVE = 1u << 21,        // progressive scan off for it (Core ProgressiveScan = False)
    DF_NO_FAST_DEPTH = 1u << 22,         // exact per-pixel depth (Settings FastDepthCalc = False)
    DF_NO_FAST_TEXTURE_SAMPLING = 1u << 23,   // exact texture sampling (Hacks FastTextureSampling = False)
    // frames shown as the VI scans them out, made from every display copy into the XFB the VI
    // shows, not each copy the moment it is made (Hacks ImmediateXFBEnable = False:
    // gx/renderer.cpp Render_PresentVIXFB)
    DF_NO_IMMEDIATE_XFB = 1u << 24,
    // with DF_NO_IMMEDIATE_XFB: each field shown at the end of its active lines, with the VI
    // registers as they are then, not at its start (Hacks EarlyXFBOutput = False, for games
    // that change them while a field scans out; hw/vi.cpp)
    DF_LATE_XFB_OUTPUT = 1u << 25,
    // each display copy shown at once, but no more than one per field (Hacks CapImmediateXFB)
    DF_CAP_IMMEDIATE_XFB = 1u << 26,
    DF_NO_PIXEL_LIGHTING = 1u << 27,     // per-pixel lighting off for it (Settings EnablePixelLighting = False)
    // stereoscopic 3D: depth copies made from the left eye only (Stereoscopy StereoEFBMonoDepth)
    DF_STEREO_MONO_DEPTH = 1u << 28,
};

// Settings with a value (runtime/dolphin_game_values.inc)
enum : uint32_t
{
    DV_MISSING_COLOR = 0,   // the colour of a vertex without one, RGBA (Dolphin's MissingColorValue;
                            // its default is white)
    DV_MEMCARD_SIZE = 1,    // the memory card's size: 4 Mbit << this (Dolphin's MemoryCardSize; hw/exi.cpp)
    DV_SUGGESTED_ASPECT = 2,   // the shape the game is made for (SuggestedAspectRatio: 2 = 4:3 only; gx/video.cpp)
    DV_STEREO_CONVERGENCE = 3, // stereoscopic 3D convergence that suits the game (StereoConvergence; gx/renderer.cpp)
    DV_MSAA = 4,            // anti-aliasing samples the game is limited to (Settings MSAA; 0 or 1: none; gx/renderer.cpp)
    // the byte RAM gets where an EFB copy kept on the GPU went, so a game's own fill of that
    // memory is seen as a change (Hacks EFBToTextureClearByte; gx/renderer.cpp)
    DV_EFB_CLEAR_BYTE = 5,
    DV_MAX_ANISOTROPY = 6,  // Enhancements MaxAnisotropy (0xFFFFFFFF, -1: the game's own, no forced anisotropy)
    // how many 8-byte words of a texture are checked when it's loaded again within a frame
    // (Settings SafeTextureCacheColorSamples; 0: every byte; Dolphin's default 128; gx/renderer.cpp)
    DV_TEX_SAMPLES = 7,
};
// A value Dolphin's settings give the game ID, layered like the flags; false: none (the default)
bool DolphinValue_For(const std::string& gameId, uint32_t which, uint32_t& value);

// The needs for a game ID (RENE8P): Dolphin's files for its first letter, first three
// characters and whole ID, later ones overriding earlier ones.
uint32_t DolphinFlags_For(const std::string& gameId);
// "single core, real MMU page faults, ..." for the log
std::string DolphinFlags_Describe(uint32_t flags);
