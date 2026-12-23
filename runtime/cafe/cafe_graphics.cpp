// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_graphics.h"

#include "cafe_loader.h"
#include "Cafe/CafeSystem.h"
#include "Cafe/HW/Latte/Core/Latte.h"
#include "Cafe/HW/Latte/Core/LatteTiming.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.h"
#include "Cafe/OS/libs/TCL/TCL.h"
#include "Cafe/OS/libs/gx2/GX2.h"
#include "config/ActiveSettings.h"

// for LattePerformanceMonitor.h, which measures the PC's time
uint64 PPCTimer_getRawTsc() { return (uint64)std::chrono::steady_clock::now().time_since_epoch().count(); }
uint64 PPCTimer_tscToMicroseconds(uint64 time)
{
    return (uint64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::duration((sint64)time)).count();
}

// (counted by VulkanPipelineCompiler.cpp; Cemu shows them on its overlay)
std::atomic_int g_compiling_pipelines, g_compiling_pipelines_async;
std::atomic_uint64_t g_compiling_pipelines_syncTimeSum;

// (as in Cemu's ActiveSettings.cpp, without its two settings: GX2SetTVGamma and GX2SetDRCGamma change it)
float ActiveSettings::GetTVGamma() { return 2.2f + LatteGPUState.tvGamma; }
float ActiveSettings::GetDRCGamma() { return 2.2f + LatteGPUState.drcGamma; }

namespace coreinit { uint64 OSGetTitleID(); }
namespace GX2 { void _GX2DriverReset(); }
uint64 CafeSystem::GetForegroundTitleId() { return coreinit::OSGetTitleID(); }

namespace cafe
{
// Whether a screen shows anything, and the size it stretches the game's picture from: without effect, as in Cemu
// (which has only GX2SetDRCScale). The picture handed over has its own size.
static void Ignored() {}

void InitializeGraphicsLibraries(const std::string& cacheFolder)
{
    ActiveSettings::s_cache = _utf8ToPath(cacheFolder);
    for (const char* name : { "GX2SetTVEnable", "GX2SetDRCEnable", "GX2SetTVScale" }) cafeExportRegisterFunc(Ignored, "gx2", name, 0);
    for (COSModule* library : { TCL::GetModule(), GX2::GetModule() })
    {
        library->RPLMapped();
        library->rpl_entry(0, coreinit::RplEntryReason::Loaded);
    }
}
void ReleaseGraphicsLibraries()
{
    GX2::_GX2DriverReset();
    GX2::GetModule()->RPLUnmapped();
    TCL::GetModule()->RPLUnmapped();
}

static bool s_running = false;       // (guest threads and, after them, the thread that ran them)
static uint64 s_pictures = 0;        // picture changes since the start
static uint64 s_start = 0;

// The television takes 59.94 pictures a second.
static uint64 PictureTime(uint64 number) { return s_start + number * (Espresso::CORE_CLOCK * 1001 / 1000) / 60; }
static void PictureDue(void*)
{
    LatteTiming_signalVsync();
    s_pictures++;
    AddEvent(PictureTime(s_pictures + 1), PictureDue, nullptr);
}

void StartGraphics()
{
    if (s_running) return;
    std::string error;
    HostWork(Espresso::CORE_CLOCK / 1000, [&]
    {
        if (LastWork()) return;      // (the game is ended already)
        try
        {
            if (!InitializeGlobalVulkan()) throw std::runtime_error("Vulkan is not installed on this PC, or is too old");
            g_renderer = std::make_unique<VulkanRenderer>();
            error = Latte_Start();
        }
        catch (const std::exception& problem) { error = problem.what(); }
    });
    if (!error.empty()) GameFailed("The game's pictures can't be drawn: " + error + ". A new driver for the graphics card may help.");
    __OSLockScheduler();
    s_running = true;
    s_pictures = 0;
    s_start = Cycles();
    AddEvent(PictureTime(1), PictureDue, nullptr);
    __OSUnlockScheduler();
}
bool GraphicsRunning() { return s_running; }

void EndGraphics()
{
    Latte_Stop();
    g_renderer.reset();              // (only there if the start failed)
    s_running = false;
}

void TellGame(void (*what)(void*), void* argument)
{
    __OSLockScheduler();
    AddEvent(CyclesFromOutside(), what, argument);
    __OSUnlockScheduler();
}
uint64 TicksFromGraphics()
{
    __OSLockScheduler();
    const uint64 cycles = CyclesFromOutside();
    __OSUnlockScheduler();
    return cycles / kCyclesPerTick;
}
}
