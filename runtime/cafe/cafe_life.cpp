// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_life.h"

#include <atomic>
#include <chrono>

#include "coreinit/coreinit_MessageQueue.h"
#include "coreinit/coreinit_Thread.h"

namespace cafe
{
namespace
{
uint64 s_title;
bool s_homeMenu, s_leaving;
std::atomic<bool> s_gaveUp{false};
bool s_ready = false, s_asked = false;     // (under the scheduler lock) it can be told; it is to be told once it can

void Tell(coreinit::SysMessageId what, uint32 value)
{
    StackAllocator<coreinit::OSMessage> message;
    memset(message.GetPointer(), 0, sizeof(coreinit::OSMessage));
    message->data0 = (uint32)what;
    message->data1 = value;
    coreinit::OSSendMessage(coreinit::OSGetSystemMessageQueue(), message.GetPointer(), 0);
}
// How far it has come with leaving, in the log: a game that doesn't leave shows there where it stands
std::chrono::steady_clock::time_point s_since;
CafeStaticVar<OSThread_t> s_thread{coreinit::g_coreinitStaticData};
CafeStaticVar<uint8, 0x4000> s_stack{coreinit::g_coreinitStaticData};
CafeStaticVar<coreinit::OSSemaphore> s_toDo{coreinit::g_coreinitStaticData};

// (a guest thread: messages are sent by one)
void SystemThread(PPCContext& __restrict, uint8_t* __restrict)
{
    coreinit::OSWaitSemaphore(s_toDo.GetPtr());
    s_leaving = true;
    s_since = std::chrono::steady_clock::now();
    Step("asked to give up the screen");
    Tell(coreinit::SysMessageId::MsgReleaseForeground, 1);
    coreinit::OSWaitSemaphore(s_toDo.GetPtr());     // (it has given up the screen)
    s_gaveUp = true;
    Step("it gave up the screen; told to end");
    Tell(coreinit::SysMessageId::MsgExit, 0);
}
void Signal(void*) { coreinit::OSSignalSemaphoreInternal(s_toDo.GetPtr(), false); }

uint32 SYSRelaunchTitle(uint32, void*)
{
    // (what WHBProcShutdown and others end with; there is no menu to go back to)
    GameLeft(0);
    return 0;
}
}

bool GaveUpScreen() { return s_gaveUp; }
void Step(const char* what)
{
    if (s_leaving) LOG_INFO("leaving: {} ({} ms)", what, std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - s_since).count());
}

void InitializeLife(const GameSetup& setup)
{
    s_title = setup.title;
    s_homeMenu = true;
    s_leaving = false;
    s_gaveUp = false;
    coreinit::OSInitSemaphore(s_toDo.GetPtr(), 0);
    coreinit::OSCreateThreadType(s_thread.GetPtr(), MakeCallable(SystemThread), 0, nullptr, s_stack.GetPtr() + s_stack.GetByteSize(),
                                 (sint32)s_stack.GetByteSize(), 1, 7, OSThread_t::THREAD_TYPE::TYPE_IO);
    coreinit::OSResumeThread(s_thread.GetPtr());
    __OSLockScheduler();
    if (setup.leaveAfter) AddEvent(setup.leaveAfter * (Espresso::CORE_CLOCK / 1000), Signal, nullptr);
    if (s_asked) AddEvent(0, Signal, nullptr);
    s_ready = true;
    __OSUnlockScheduler();
}
void AskToLeave()
{
    __OSLockScheduler();
    if (s_ready && !s_asked) AddEvent(CyclesFromOutside(), Signal, nullptr);      // (once: by the player or by itself, SYSLaunchMenu)
    s_asked = true;
    __OSUnlockScheduler();
}
void EndLife()
{
    __OSLockScheduler();
    s_ready = s_asked = false;
    __OSUnlockScheduler();
}
}

namespace coreinit
{
uint32 OSGetPFID() { return 15; }        // a game in front, as Cemu has it
uint32 OSGetUPID() { return OSGetPFID(); }
uint64 OSGetTitleID() { return cafe::s_title; }
uint32 __OSGetProcessSDKVersion() { return 21213; }     // (the last one: nothing older is promised)
bool OSIsHomeButtonMenuEnabled() { return cafe::s_homeMenu; }
bool OSEnableHomeButtonMenu(bool on) { cafe::s_homeMenu = on; return true; }
void OSReleaseForeground()
{
    // each core's proc_ui thread says so; the game leaves once core 1's has
    if (cafe::s_leaving && OSGetCoreId() == 1) OSSignalSemaphore(cafe::s_toDo.GetPtr());
}
void OSSavesDone_ReadyToRelease() {}
// (the time a thread runs before one of its own rank gets a turn stays the console's usual one)
bool OSSetThreadRunQuantum(OSThread_t*, uint32) { return true; }

void InitializeLife()
{
    cafeExportRegister("coreinit", OSGetPFID, 0);
    cafeExportRegister("coreinit", OSGetUPID, 0);
    cafeExportRegister("coreinit", OSGetTitleID, 0);
    cafeExportRegister("coreinit", __OSGetProcessSDKVersion, 0);
    cafeExportRegister("coreinit", OSIsHomeButtonMenuEnabled, 0);
    cafeExportRegister("coreinit", OSEnableHomeButtonMenu, 0);
    cafeExportRegister("coreinit", OSReleaseForeground, 0);
    cafeExportRegister("coreinit", OSSavesDone_ReadyToRelease, 0);
    cafeExportRegister("coreinit", OSSetThreadRunQuantum, 0);
    cafeExportRegisterFunc(cafe::SYSRelaunchTitle, "sysapp", "SYSRelaunchTitle", 0);
    cafe::InitializeOffline();
    cafe::InitializeSaves();
    cafe::InitializeWindows();
    cafe::InitializeFilms();
    cafe::InitializeLittleLibs();
}
}
