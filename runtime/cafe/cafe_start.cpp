// SPDX-License-Identifier: GPL-3.0-or-later
// Starts and ends a Wii U game (cafe_loader.h RunGame): the order of the steps is coreinit's
// (Cemu's coreinit.cpp RPLMapped and rpl_entry), the steps themselves are in coreinit/.
#include "cafe_graphics.h"
#include "cafe_film_decoder.h"
#include "cafe_files.h"
#include "cafe_legacy.h"
#include "cafe_life.h"
#include "cafe_missing.h"
#include "cafe_pad.h"
#include "cafe_screen.h"
#include "cafe_sound.h"
#include "cafe_loader.h"
#include "common/PPCCallback.h"
#include "coreinit/coreinit_Alarm.h"
#include "coreinit/coreinit_Atomic.h"
#include "coreinit/coreinit_Coroutine.h"
#include "coreinit/coreinit_DynLoad.h"
#include "coreinit/coreinit_FG.h"
#include "coreinit/coreinit_FS.h"
#include "coreinit/coreinit_LockedCache.h"
#include "coreinit/coreinit_MPQueue.h"
#include "coreinit/coreinit_OSScreen.h"
#include "coreinit/coreinit_SystemInfo.h"
#include "coreinit/coreinit_GHS.h"
#include "coreinit/coreinit_MEM.h"
#include "coreinit/coreinit_MEM_BlockHeap.h"
#include "coreinit/coreinit_MEM_ExpHeap.h"
#include "coreinit/coreinit_MEM_FrmHeap.h"
#include "coreinit/coreinit_Memory.h"
#include "coreinit/coreinit_MessageQueue.h"
#include "coreinit/coreinit_Misc.h"
#include "coreinit/coreinit_Spinlock.h"
#include "coreinit/coreinit_SysHeap.h"
#include "coreinit/coreinit_Thread.h"
#include "coreinit/coreinit_Time.h"

#include <thread>
#include <cstring>
#include <utility>

std::optional<CoreinitSharedData> gCoreinitData;
void coreinit_start(PPCContext* cpu);

namespace coreinit
{
extern uint32be* g_cppExceptionInit;
extern uint32be* g_cppExceptionCleanup;

// -- small functions about the console itself --
static uint32 OSGetCoreCount() { return Espresso::CORE_COUNT; }
static uint32 OSGetMainCoreId() { return 1; }
// (a console as sold, as Cemu answers)
static uint32 OSGetConsoleType() { return 0x03000050; }
static bool OSIsMainCore() { return OSGetCoreId() == 1; }
static uint32 OSGetStackPointer() { return cafe::CurrentCpu()->r[1]; }
static uint32 OSIsDebuggerInitialized() { return 0; }
static uint32 OSIsDebuggerPresent() { return 0; }
static void OSPanic(const char* file, sint32 line, const char* text)
{
    cafe::GameFailed(std::format("The game stopped with an error: {} ({}:{})", text ? text : "", file ? file : "", line));
}
static void coreinit_exit(sint32 code)
{
    if (gCoreinitData->__atexit_cleanup) PPCCoreCallback(gCoreinitData->__atexit_cleanup.GetMPTR(), code);
    if (gCoreinitData->__stdio_cleanup) PPCCoreCallback(gCoreinitData->__stdio_cleanup.GetMPTR());
    cafe::GameLeft(code);
}
static void __PPCExit(sint32 code) { cafe::GameLeft(code); }

// -- code a game makes while it runs: the interpreter runs it from where it lies (cafe_cpu.h), so there
// is no copy of it that a change would have to be told to --
constexpr uint32 kMadeCodeSize = 0x01000000;
static void OSGetCodegenVirtAddrRange(uint32be* start, uint32be* size)
{
    constexpr uint32 kStart = cafe::kSystemArea - kMadeCodeSize;     // the end of the code area
    if (cafe::CodeEnd() > kStart) cafe::GameFailed("The game's code leaves no room for the code it makes itself.");
    *start = kStart;
    *size = kMadeCodeSize;
}
static uint32 OSCodegenCopy(void* to, const void* from, uint32 size)
{
    memmove(to, from, size);
    return 0;
}
static bool OSSwitchSecCodeGenMode(bool) { return true; }
static void ICInvalidateRange(uint32, uint32) {}

static void InitializeCore()
{
    cafeExportRegister("coreinit", OSGetCodegenVirtAddrRange, 0);
    cafeExportRegister("coreinit", OSCodegenCopy, 0);
    cafeExportRegister("coreinit", OSSwitchSecCodeGenMode, 0);
    cafeExportRegister("coreinit", ICInvalidateRange, 0);
    cafeExportRegister("coreinit", OSGetCoreCount, 0);
    cafeExportRegister("coreinit", OSGetMainCoreId, 0);
    cafeExportRegister("coreinit", OSGetConsoleType, 0);
    cafeExportRegister("coreinit", OSIsMainCore, 0);
    cafeExportRegister("coreinit", OSGetStackPointer, 0);
    cafeExportRegister("coreinit", OSIsDebuggerInitialized, 0);
    cafeExportRegister("coreinit", OSIsDebuggerPresent, 0);
    cafeExportRegister("coreinit", OSPanic, 0);
    cafeExportRegisterFunc(coreinit_exit, "coreinit", "exit", 0);
    cafeExportRegister("coreinit", __PPCExit, 0);
}
}

namespace coreinit { void InitializeLife(); }
namespace cafe
{
void AddArguments(const std::vector<std::string>& arguments);

static GameEnd s_end{ GameEnd::Waits, 0, {} };   // (as it is between two games: one may be stopped before it began)
static bool s_cutOff = false;                     // it was ended, or failed; else it ended itself
static std::mutex s_endLock;
static std::function<void(const std::string&, const std::string&)> s_tell;   // (set while no other thread runs)

void TellPlayer(const std::string& title, const std::string& text)
{
    LOG_WARN("{}: {}", title, text);
    if (s_tell) s_tell(title, text);
}

static void EndWith(GameEnd end)
{
    {
        std::lock_guard lock(s_endLock);
        if (s_end.how == GameEnd::Waits) { s_cutOff = end.how == GameEnd::Failed; s_end = std::move(end); }   // (the first reason counts)
    }
    StopThreads();
    for (;;) PPCCore_switchToScheduler();     // (the calling thread is not resumed)
}
void GameFailed(const std::string& text)
{
    LOG_ERROR("{}", text);
    EndWith({ GameEnd::Failed, 0, text });
    std::abort();
}
void GameLeft(sint32 code) { EndWith({ GameEnd::Left, code, {} }); }

void StopGame()
{
    {
        std::lock_guard lock(s_endLock);
        if (s_end.how == GameEnd::Waits) { s_cutOff = true; s_end = { GameEnd::Left, 0, {} }; }
    }
    StopThreads();
}

static void PrepareCoreinit([[maybe_unused]] const std::string& cacheFolder)
{
    using namespace coreinit;
    gCoreinitData.emplace(*DataItem<MEMPTR<void>>("coreinit", "MEMAllocFromDefaultHeap"), *DataItem<MEMPTR<void>>("coreinit", "MEMAllocFromDefaultHeapEx"),
                          *DataItem<MEMPTR<void>>("coreinit", "MEMFreeToDefaultHeap"), *DataItem<MEMPTR<void>>("coreinit", "__atexit_cleanup"),
                          *DataItem<MEMPTR<void>>("coreinit", "__stdio_cleanup"));
    g_cppExceptionInit = DataItem<uint32be>("coreinit", "__cpp_exception_init_ptr");
    g_cppExceptionCleanup = DataItem<uint32be>("coreinit", "__cpp_exception_cleanup_ptr");
    PrepareGHSRuntime();
    InitializeCore();
    InitializeSysHeap();
    InitializeMEM();
    InitializeMEMFrmHeap();
    InitializeMEMUnitHeap();
    InitializeMEMBlockHeap();
    expheap_load();
    InitializeFG();
    InitializeDynLoad();
    InitializeGHS();
    InitializeAtomic();
    InitializeMemory();
    InitializeTimeAndCalendar();
    MapAlarmExports();
    InitializeSpinlock();
    InitializeMessageQueue();
    InitializeReports();
    InitializeFS();
    InitializeCoroutine();
    InitializeMP();
    InitializeLC();
    InitializeSystemInfo();
    InitializeOSScreen();
    coreinit::InitializeLife();
    proc_ui::Initialize();
    vpad::Initialize();
#ifndef CAFE_NO_GRAPHICS
    InitializeGraphicsLibraries(cacheFolder);
    InitializeSoundLibraries();
    cafe::InitializeZlib();
#endif
}

GameEnd RunGame(const GameSetup& setup)
{
    uint8* memory = MapConsoleMemory();
    if (!memory) return { GameEnd::Failed, 0, "The PC has no room for the game's memory (4 GB of addresses, about 1.2 GB used)." };
    std::string error;
    s_tell = setup.tell;
    ForgetPictures();
    StartThreads(memory, setup.threads);
    if (setup.imageBytes ? LoadImageBytes({ setup.imageBytes, setup.imageBytes + setup.imageSize }, error) : LoadImageFile(setup.image, error))
    {
        AddArguments(setup.arguments);
        PrepareCoreinit(setup.cache);
        InitializeSharedFonts(setup.font);
        BindImports(setup.code);
        // (now and not with the first film: that is asked for by a thread of the game, and loading a library can take long on a full PC)
        for (uint32 i = 0; i < setup.code.importCount; i++)
            if (!std::strcmp(setup.code.importNames[i].library, "h264"))
            {
                const char* why = WhyNoFilms();
                LOG_INFO("films: {}", why ? why : "the system's decoder is ready");
                break;
            }
        coreinit::InitializeAlarm();
        InitializeFiles(setup.content, setup.save, setup.card, setup.console, setup.memory);
        InitializeLife(setup);
        coreinit::GiveFirstThreadsSmallData();
        OSThread_t* first = coreinit::OSGetDefaultThread(1);
        coreinit::OSSetThreadPriority(first, 16);
        coreinit::OSRunThread(first, MakeCallable(cafeOldExport<coreinit_start>), 0, nullptr);
        // (every thread waits for good: nothing it began will be finished, so a save in the middle counts as cut off,
        // and gets its old content back instead of staying half)
        if (RunThreads())
        {
            std::lock_guard lock(s_endLock);
            if (s_end.how == GameEnd::Waits) s_cutOff = true;     // (else the first reason counts)
        }
        Step("it is over");
        FinishHostWork();        // (it may be about to start the graphics)
        // The saves before anything that waits for the graphics card: when that is busy with something else its thread can take
        // seconds to end, and the program doesn't wait for ever
        ResetFiles(s_cutOff);
        Step("its saves are settled");
        if (setup.saved) setup.saved();
#ifdef CAFE_CHECKS
        if (const char* slow = std::getenv("RECOMP_TEST_SLOW_GRAPHICS")) std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(slow)));
#endif
#ifndef CAFE_NO_GRAPHICS         // (tests of the threads and the system: no Vulkan needed)
        EndGraphics();
        Step("the graphics have ended");
        ReleaseGraphicsLibraries();
#endif
    }
    else s_end = { GameEnd::Failed, 0, error };
    EndThreads();
#ifndef CAFE_NO_GRAPHICS
    ForgetZlib();
    ReleaseSoundLibraries();     // (after the threads: the AX library's own thread lies in its memory)
#endif
    ForgetFilms();
    proc_ui::ReleaseMemory();
    EndLife();
    TellMissing();
    s_tell = nullptr;
    gCoreinitData.reset();
    std::lock_guard lock(s_endLock);
    s_end.forced = s_cutOff && s_end.how == GameEnd::Left;
    s_cutOff = false;
    return std::exchange(s_end, { GameEnd::Waits, 0, {} });
}
}
