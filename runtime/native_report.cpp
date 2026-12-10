// SPDX-License-Identifier: GPL-2.0-only
// native_report.h: what a game still uses of the console's hardware while it plays.
#include "native_report.h"
#include "ios/disc.h"
#include "log.h"
#include "platform/platform.h"
#include "region.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>

std::string DSPLLE_ReportLine();   // audio/dsp_lle/dsp_lle.cpp: how the sound was made

namespace
{
// hw/mmio.cpp's Block order, each with the console part and the SDK library above it (the layer
// that would replace it)
struct BlockInfo { const char* name; const char* layer; };
constexpr BlockInfo kBlocks[] = {
    { "CP", "graphics (GX)" },       { "PE", "graphics (GX)" },       { "VI", "video (VI)" },
    { "PI", "interrupts, FIFO (OS/GX)" }, { "MI", "memory (OS)" },    { "DSP", "sound (DSP/AR)" },
    { "DI", "disc (DVD)" },          { "SI", "controllers (SI/PAD)" }, { "EXI", "memory card, RTC (EXI/CARD)" },
    { "AI", "audio out (AI)" },      { "GXFIFO", "graphics commands (GX pipe)" }, { "HLW", "Wii hardware (IOS)" },
    { "HLW_DI", "Wii disc (DI)" },   { "EFB", "frame buffer reads/writes (GX)" }, { "UNKNOWN", "unmapped" },
};
constexpr int kCount = sizeof(kBlocks) / sizeof(kBlocks[0]);

// (written only on the game thread: a plain add, no locked instruction on the hot path; the
// report's thread reads them relaxed, a count a moment old is fine)
std::atomic<uint64_t> s_reads[kCount], s_writes[kCount];
std::atomic<uint64_t> s_interp{ 0 };
const auto s_start = std::chrono::steady_clock::now();

void Bump(std::atomic<uint64_t>& c, uint64_t n) { c.store(c.load(std::memory_order_relaxed) + n, std::memory_order_relaxed); }
}

void NativeReport_Mmio(int block, bool write)
{
    if (block < 0 || block >= kCount) block = kCount - 1;
    Bump(write ? s_writes[block] : s_reads[block], 1);
}

void NativeReport_Interpreted(uint64_t steps) { Bump(s_interp, steps); }

void NativeReport_Write()
{
    const std::string& data = Disc_DataDir();
    if (data.empty()) return;   // (a disc image: no install to put it in)
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_start).count();
    if (secs < 1) return;
    std::string t = std::format("# RecompArch native report: what {} still used of the console's hardware\n"
                                "# (runtime/native_report.h; read by tools/build_generated.py)\n"
                                "seconds {:.0f}\n", Region_Current().gameId, secs);
    // per part: "hw <block> <reads> <writes> <per second> <layer>"
    for (int i = 0; i < kCount; i++)
    {
        uint64_t r = s_reads[i].load(std::memory_order_relaxed), w = s_writes[i].load(std::memory_order_relaxed);
        if (r || w) t += std::format("hw {} {} {} {:.0f} {}\n", kBlocks[i].name, r, w, (r + w) / secs, kBlocks[i].layer);
    }
    t += std::format("interpreted {}\n", s_interp.load(std::memory_order_relaxed));
    t += DSPLLE_ReportLine() + "\n";
    // (graphics: always the GPU command stream until a native GX layer exists)
    t += "graphics command-stream\n";
    // written whole each time, through a temporary file (never half a report)
    namespace fs = std::filesystem;
    fs::path p = fs::path(data) / "native_report.txt", tmp = p;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return;
        f << t;
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);
}
