// SPDX-License-Identifier: GPL-2.0-or-later
// Dolphin's per-game needs (dolphin_flags.h): a table made from its GameSettings files.
#include "dolphin_flags.h"

#include <cstring>

namespace
{
struct Entry
{
    const char* stem;   // a game ID, its first 3 characters or its first letter
    uint32_t set;       // settings that file sets
    uint32_t need;      // of those, the ones it needs
};

const Entry kEntries[] = {
#include "dolphin_game_flags.inc"
};

struct ValueEntry
{
    const char* stem;
    uint32_t which;     // DV_*
    uint32_t value;
};

const ValueEntry kValues[] = {
#include "dolphin_game_values.inc"
};
}

bool DolphinValue_For(const std::string& gameId, uint32_t which, uint32_t& value)
{
    bool found = false;
    // the same order as the flags: first letter, first three characters, whole ID
    for (size_t len : { (size_t)1, (size_t)3, (size_t)6 })
    {
        if (gameId.size() < len) break;
        std::string stem = gameId.substr(0, len);
        for (const ValueEntry& e : kValues)
            if (stem == e.stem && e.which == which)
            {
                value = e.value;
                found = true;
            }
    }
    return found;
}

uint32_t DolphinFlags_For(const std::string& gameId)
{
    uint32_t flags = 0;
    // Dolphin's order: the first letter, the first three characters, the whole ID
    for (size_t len : { (size_t)1, (size_t)3, (size_t)6 })
    {
        if (gameId.size() < len) break;
        std::string stem = gameId.substr(0, len);
        for (const Entry& e : kEntries)
            if (stem == e.stem)
                flags = (flags & ~e.set) | e.need;
    }
    return flags;
}

std::string DolphinFlags_Describe(uint32_t flags)
{
    static const struct { uint32_t bit; const char* text; } kNames[] = {
        { DF_SINGLE_CORE, "single core (CPU and GPU in step)" },
        { DF_MMU, "real MMU page faults" },
        { DF_FPRF, "FPRF result flags" },
        { DF_DSP_LLE, "LLE audio (unusual DSP ucode)" },
        { DF_DIV_BY_ZERO, "floating-point divide-by-zero exceptions" },
        { DF_ACCURATE_NANS, "exact NaN results" },
        { DF_NO_IDLE_SKIP, "no GPU sync while idle" },
        { DF_PAGETABLE_CHANGES, "page table changes at run time" },
        { DF_EFB_ACCESS, "CPU access to EFB pixels" },
        { DF_EFB_COPY_TO_RAM, "EFB copies written to RAM" },
        { DF_XFB_TO_RAM, "XFB written to RAM" },
        { DF_NO_DEFER_EFB_COPIES, "EFB copies in RAM at once" },
        { DF_EFB_FORMAT_CHANGES, "EFB pixel format changes" },
        { DF_BBOX, "bounding box" },
        { DF_PERF_QUERIES, "PE performance counters" },
        { DF_ARBITRARY_MIPMAPS, "hand-drawn mipmaps detected" },
        { DF_NO_SCALED_EFB_COPY, "EFB copies at native resolution" },
        { DF_VERTEX_ROUNDING, "vertex rounding" },
        { DF_NO_FORCED_FILTERING, "no forced texture filtering" },
        { DF_LOW_DCBZ, "no dcbz into low MEM1" },
        { DF_PAL60, "PAL60" },
        { DF_NO_PROGRESSIVE, "no progressive scan" },
        { DF_NO_FAST_DEPTH, "exact per-pixel depth" },
        { DF_NO_FAST_TEXTURE_SAMPLING, "exact texture sampling" },
        { DF_NO_IMMEDIATE_XFB, "frames shown as the VI scans them out" },
        { DF_LATE_XFB_OUTPUT, "each field shown at its end" },
        { DF_CAP_IMMEDIATE_XFB, "no more than one frame a field" },
        { DF_NO_PIXEL_LIGHTING, "no per-pixel lighting" },
        { DF_STEREO_MONO_DEPTH, "depth copies from one eye (3D)" },
    };
    std::string s;
    for (const auto& n : kNames)
        if (flags & n.bit)
            s += (s.empty() ? "" : ", ") + std::string(n.text);
    return s;
}
