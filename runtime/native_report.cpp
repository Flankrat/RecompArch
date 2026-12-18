// SPDX-License-Identifier: GPL-2.0-or-later
// native_report.h: what a game still uses of the console's hardware while it plays.
#include "native_report.h"
#include "ios/disc.h"
#include "log.h"
#include "platform/platform.h"
#include "region.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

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
std::atomic<uint64_t> s_lowReads[kCount], s_lowWrites[kCount];   // (NativeReport_Lowered)
std::atomic<uint64_t> s_interp{ 0 };
const auto s_start = std::chrono::steady_clock::now();

void Bump(std::atomic<uint64_t>& c, uint64_t n) { c.store(c.load(std::memory_order_relaxed) + n, std::memory_order_relaxed); }
}

// (the DSP block's 0x200 bytes of registers, by 16-bit register)
static std::atomic<uint64_t> s_dspRegReads[0x100], s_dspRegWrites[0x100];
static std::atomic<uint64_t> s_irqCtlReads, s_irqCtlWrites;   // (0x0A in the interrupt handlers)
static std::atomic<uint64_t> s_irqCtlLowReads, s_irqCtlLowWrites;   // (of those, lowered ones)
void NativeReport_DspReg(uint32_t off, bool write, bool irq, bool low)
{
    if (irq && off == 0x0A)
    {
        Bump(write ? s_irqCtlWrites : s_irqCtlReads, 1);
        if (low) Bump(write ? s_irqCtlLowWrites : s_irqCtlLowReads, 1);
        return;
    }
    off = (off >> 1) & 0xFF;
    Bump(write ? s_dspRegWrites[off] : s_dspRegReads[off], 1);
}

// (the audio interface's 0x20 bytes of registers, by 32-bit register)
static std::atomic<uint64_t> s_aiRegReads[8], s_aiRegWrites[8];
void NativeReport_AiReg(uint32_t off, bool write)
{
    off = (off >> 2) & 7;
    Bump(write ? s_aiRegWrites[off] : s_aiRegReads[off], 1);
}

static std::atomic<uint64_t> s_pipeTakes, s_pipeRam;   // (game thread only, as s_writes)
void NativeReport_GxPipe(bool toRam)
{
    Bump(s_pipeTakes, 1);
    if (toRam) Bump(s_pipeRam, 1);
}

void NativeReport_Mmio(int block, bool write)
{
    if (block < 0 || block >= kCount) block = kCount - 1;
    Bump(write ? s_writes[block] : s_reads[block], 1);
}

void NativeReport_Lowered(int block, bool write)
{
    if (block < 0 || block >= kCount) block = kCount - 1;
    Bump(write ? s_lowWrites[block] : s_lowReads[block], 1);
}

// where the interpreter ran, by entry (kind << 32 | entry): its steps. Bumped at most once per
// 4096 steps and once per run, so a lock is cheap here; the report reads it from its thread
static std::mutex s_whereLock;
static std::unordered_map<uint64_t, uint64_t> s_where;

void NativeReport_Interpreted(int kind, uint32_t entry, uint64_t steps)
{
    if (!steps) return;
    Bump(s_interp, steps);
    std::lock_guard lk(s_whereLock);
    s_where[(uint64_t)kind << 32 | entry] += steps;
}

// "interpreted-at <kind> <entry> <steps>": the 8 places that ran the most (a plain run of code
// with no way in, a game's own exception vector, a patched instruction, the rest of a function
// written over while playing)
static std::string InterpretedWhere()
{
    static const char* const kKind[kInterpKinds] = { "run", "vector", "patch", "rest" };
    std::vector<std::pair<uint64_t, uint64_t>> v;
    {
        std::lock_guard lk(s_whereLock);
        v.assign(s_where.begin(), s_where.end());
    }
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    std::string t;
    for (size_t i = 0; i < v.size() && i < 8; i++)
    {
        int k = (int)(v[i].first >> 32);
        t += std::format("interpreted-at {} {:08x} {}\n", k < kInterpKinds ? kKind[k] : "?", (uint32_t)v[i].first, v[i].second);
    }
    return t;
}

uint64_t DSP_NativeMailCalls();   // (hw/dsp.h)
uint64_t DSP_DirectFrames();
uint64_t DSP_NativeYields();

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
        // (the DSP block without its interrupts' control register accesses: those are the "irq" line)
        // (the lowered ones in the "lowered DSP" line)
        if (std::string_view(kBlocks[i].name) == "DSP")
        {
            const uint64_t ir = s_irqCtlReads.load(std::memory_order_relaxed), iw = s_irqCtlWrites.load(std::memory_order_relaxed);
            const uint64_t lr = s_irqCtlLowReads.load(std::memory_order_relaxed), lw = s_irqCtlLowWrites.load(std::memory_order_relaxed);
            r -= std::min(r, ir - std::min(ir, lr));
            w -= std::min(w, iw - std::min(iw, lw));
        }
        if (r || w) t += std::format("hw {} {} {} {:.0f} {}\n", kBlocks[i].name, r, w, (r + w) / secs, kBlocks[i].layer);
    }
    // per part, the game's own code reaching it through its accessor directly (tools/recomp.py
    // hw_target, hw/mmio.cpp Lowered*): "lowered <block> <reads> <writes> <per second> <layer>"
    for (int i = 0; i < kCount; i++)
    {
        uint64_t r = s_lowReads[i].load(std::memory_order_relaxed), w = s_lowWrites[i].load(std::memory_order_relaxed);
        if (std::string_view(kBlocks[i].name) == "DSP")
        {
            r -= std::min(r, s_irqCtlLowReads.load(std::memory_order_relaxed));
            w -= std::min(w, s_irqCtlLowWrites.load(std::memory_order_relaxed));
        }
        if (r || w) t += std::format("lowered {} {} {} {:.0f} {}\n", kBlocks[i].name, r, w, (r + w) / secs, kBlocks[i].layer);
    }
    // the interrupts' own use of the DSP control register (the OS's dispatcher, the AI, AR and
    // DSP handlers' acknowledgement): how the game's sound callbacks are called, not sound work
    {
        const uint64_t r = s_irqCtlReads.load(std::memory_order_relaxed), w = s_irqCtlWrites.load(std::memory_order_relaxed);
        if (r || w) t += std::format("irq DSP {} {} {:.0f} interrupt delivery (DSP control register)\n", r, w, (r + w) / secs);
    }
    // the sound registers the game still used: "dspregs <offset>:<reads>/<writes> ..." (most first)
    {
        std::vector<std::pair<uint64_t, uint32_t>> used;
        for (uint32_t i = 0; i < 0x100; i++)
            if (uint64_t n = s_dspRegReads[i].load(std::memory_order_relaxed) + s_dspRegWrites[i].load(std::memory_order_relaxed))
                used.push_back({ n, i });
        std::sort(used.rbegin(), used.rend());
        if (!used.empty())
        {
            t += "dspregs";
            for (const auto& [n, i] : used)
                t += std::format(" {:02x}:{}/{}", i * 2, s_dspRegReads[i].load(std::memory_order_relaxed),
                                 s_dspRegWrites[i].load(std::memory_order_relaxed));
            t += "\n";
        }
    }
    {
        std::string ai;
        for (uint32_t i = 0; i < 8; i++)
            if (uint64_t r = s_aiRegReads[i].load(std::memory_order_relaxed), w = s_aiRegWrites[i].load(std::memory_order_relaxed); r || w)
                ai += std::format(" {:02x}:{}/{}", i * 4, r, w);
        if (!ai.empty()) t += "airegs" + ai + "\n";
    }
    t += std::format("interpreted {}\n", s_interp.load(std::memory_order_relaxed));
    t += InterpretedWhere();
    // (and how many of the DSP library's mail calls went to the DSP natively: audio/native_dsp.cpp)
    {
        t += DSPLLE_ReportLine() + std::format(" native-mail-calls {} direct-frames {} native-yields {}",
                                               DSP_NativeMailCalls(), DSP_DirectFrames(), DSP_NativeYields()) + "\n";
    }
    // graphics: the native command port's takes (and how many went into RAM: display lists,
    // redirects), and the command bytes still written through the hardware's port
    // ("native-command-layer" when there are none: docs/fully-native.md section 3, M5)
    {
        uint64_t takes = s_pipeTakes.load(std::memory_order_relaxed), ram = s_pipeRam.load(std::memory_order_relaxed);
        uint64_t old = 0;
        for (int i = 0; i < kCount; i++)
            if (std::string_view(kBlocks[i].name) == "GXFIFO") old = s_writes[i].load(std::memory_order_relaxed);
        t += std::format("graphics {} port-takes {} to-ram {} old-path-writes {}\n",
                         takes && !old ? "native-command-layer" : "command-stream", takes, ram, old);
    }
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
