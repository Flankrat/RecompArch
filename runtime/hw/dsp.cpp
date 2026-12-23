// Copyright 2008 Dolphin Emulator Project
// Copyright 2011 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// The DSP interface (mailboxes, control register, ARAM and audio DMA), the high-level boot ROM,
// init and AX microcode stand-ins, and the audio streaming interface.
// The register semantics, mail handling and microcode stand-ins are ported from Dolphin
// (GPL-2.0-or-later): Core/HW/DSP.cpp, Core/HW/DSPHLE/DSPHLE.cpp, DSPHLE/MailHandler.cpp,
// DSPHLE/UCodes/ROM.cpp, INIT.cpp and AX.cpp, and Common/Hash.cpp (the Ector CRC).
// Modified for RecompArch: Dolphin's MMIO handler tables became the switch-style DSP_Read16/
// DSP_Write16 entry points, CoreTiming events became the guest-timebase scheduler (CPU cycles
// divided by 12), audio DMA buffers are played whole at their end, and a few behaviours are
// kept as RecompArch had them (a zero-delay DSP interrupt is immediate, a microcode change also
// drops a pending DSP interrupt, a reset leaves the audio DMA running on the high-level path,
// the AX yield delay, no register write masks, Wii ARAM DMA finishing at once).
#include "../audio/dsp_ucode_store.h"
#include "hw.h"
#include "dsp.h"
#include "../cpu/cpu.h"
#include "../kernel/memory.h"
#include "../kernel/scheduler.h"
#include "../audio/ax.h"
#include "../audio/audio_out.h"
#include "../audio/dsp_lle/dsp_lle.h"
#include "../log.h"
#include <cstring>
#include "../platform/platform.h"
#include "../config.h"
#include "../ios/disc.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <thread>
#include <deque>
#include <filesystem>
#include <fstream>
#include <vector>

// ------------------------------------------------------------------ mail between the CPU and the DSP
// A mail the DSP has for the CPU; interrupt: reading it raises the next DSP interrupt (the mail
// behind it asked for one while this one was still waiting)
struct PendingMail
{
    uint32_t value;
    bool interrupt;
};
static std::deque<PendingMail> s_mails;   // DSP -> CPU, oldest first
static uint32_t s_lastMail = 0;           // what the DSP's mailbox shows (bit 31: a mail is there)
static bool s_halted = true;              // the DSP is halted: its mailbox does not advance
static uint32_t s_mboxToDsp = 0;         // CPU -> DSP
static uint16_t s_control = 0x0804;       // DSP_CONTROL at power-on: halted, init set

// DSP_CONTROL (0xCC00500A) bits
enum : uint16_t
{
    CTL_RESET = 1u << 0,        // written as 1: the DSP restarts in its boot ROM
    CTL_ASSERT_INT = 1u << 1,   // the CPU interrupts the DSP
    CTL_HALT = 1u << 2,         // the DSP is stopped
    CTL_AID = 1u << 3,          // audio DMA interrupt pending (write 1 to clear)
    CTL_AID_MASK = 1u << 4,     // ... enabled
    CTL_ARAM = 1u << 5,         // ARAM DMA interrupt pending (write 1 to clear)
    CTL_ARAM_MASK = 1u << 6,    // ... enabled
    CTL_DSP = 1u << 7,          // DSP-to-CPU interrupt pending (write 1 to clear)
    CTL_DSP_MASK = 1u << 8,     // ... enabled
    CTL_DMA_STATE = 1u << 9,    // an ARAM DMA is under way (set by the hardware only)
    CTL_INIT_CODE = 1u << 10,   // the init microcode runs (drops by itself a little later)
    CTL_INIT = 1u << 11,        // DSP init (the SDK's DSPInit clears it)
};
static uint64_t s_initCodeClearTb = 0;   // when CTL_INIT_CODE reads back as 0
static int s_evtGenDspInterrupt = -1;    // a DSP interrupt raised some ticks after its mail
static int s_evtAIDma = -1;              // the playing audio buffer has ended
static int s_evtAramDma = -1;            // the ARAM DMA under way has ended

static void TakeThreadIrq();

// The DSP interface's line to the PI: each of AID, ARAM and DSP counts when the mask bit just
// above it is set as well
static void UpdateInterrupts()
{
    TakeThreadIrq();
    const uint16_t ints = CTL_AID | CTL_ARAM | CTL_DSP;
    PI_SetInterrupt(INT_CAUSE_DSP, ((s_control >> 1) & s_control & ints) != 0);
}

// The DSP interrupts the CPU: now (a zero delay, so the CPU's next interrupt check sees it), or
// delayTicks ticks from now through an event
static void GenerateDSPInterrupt(uint64_t delayTicks = 0)
{
    if (delayTicks == 0)
    {
        s_control |= CTL_DSP;
        UpdateInterrupts();
        return;
    }
    Sched_ScheduleIn(s_evtGenDspInterrupt, delayTicks);
}

// The DSP's own thread (LleThread) raising an interrupt: s_control is the CPU thread's, so the
// thread only notes it and wakes the CPU, whose interrupt check runs the scheduler's poll hooks
// (Sched_RunDue), where TakeThreadIrq puts it in s_control and asserts it, as
// GenerateDSPInterrupt would have at once
static thread_local bool t_onLleThread = false;
static std::atomic<bool> s_lleThreadIrq{ false };
void DSP_RaiseInterrupt()
{
    if (t_onLleThread)
    {
        s_lleThreadIrq.store(true, std::memory_order_release);
        g_ppcIrqPending = 1;
        Sched_WakeIdle();
        return;
    }
    GenerateDSPInterrupt(0);
}

static void TakeThreadIrq()
{
    if (s_lleThreadIrq.load(std::memory_order_relaxed) && s_lleThreadIrq.exchange(false, std::memory_order_acquire))
    {
        s_control |= CTL_DSP;
        UpdateInterrupts();
    }
}

// For the hang watchdog (kernel/crash.cpp): the DSP's control register, whether it is
// halted, and the mails waiting for the CPU (a game's handler that waits for a mail which
// never comes spins in its DSP interrupt handler)
static std::string LleDebug();   // (below, with the instruction-level DSP's state)

std::string DSP_DebugState()
{
    std::string s = std::format("control={:04x} halted={} mails={}", s_control, s_halted, s_mails.size());
    for (size_t i = 0; i < std::min<size_t>(s_mails.size(), 4); i++)
        s += std::format(" {:08x}{}", s_mails[i].value, s_mails[i].interrupt ? "!" : "");
    s += std::format(" last={:08x}", s_lastMail);
    // the instruction-level DSP's own state (the above is the high-level path's): where it is,
    // and how the CPU's side runs it (its thread, a slice or a run ahead handed to it, parked)
    s += LleDebug();
    return s;
}

void DSP_PushMail(uint32_t mail, bool interrupt, uint64_t delayTicks)
{
    if (interrupt)
    {
        // nothing ahead of it: the interrupt comes now (or after the delay); otherwise the CPU
        // reading the mail in front raises it
        if (s_mails.empty())
            GenerateDSPInterrupt(delayTicks);
        else
            s_mails.front().interrupt = true;
    }
    s_mails.push_back({ mail, false });
}

// The high half of the DSP's mailbox: the oldest waiting mail shows up here first
static uint16_t ReadMailHigh()
{
    if (!s_halted && !s_mails.empty()) s_lastMail = s_mails.front().value;
    return (uint16_t)(s_lastMail >> 16);
}

// The low half: reading it takes the mail. Bit 31 drops afterwards, so the next high read says
// "no new mail" while its other bits still show the last mail
static uint16_t ReadMailLow()
{
    if (!s_halted && !s_mails.empty())
    {
        const PendingMail m = s_mails.front();
        s_mails.pop_front();
        s_lastMail = m.value;
        if (m.interrupt) GenerateDSPInterrupt(0);
    }
    s_lastMail &= ~0x80000000u;
    return (uint16_t)s_lastMail;
}

// ------------------------------------------------------------------ the DSP at the instruction level
// For the games Dolphin runs with DSPHLE = False (main.cpp sets g_dspLleWanted from DF_DSP_LLE):
// the DSP runs its own ROM and the game's microcode (audio/dsp_lle, Dolphin's interpreter), and
// the mailboxes and the control register's DSP bits are its, not the high-level code's below.
// Started on the DSP's first use (the game is chosen by then). As Dolphin's HW/DSP.cpp with
// DSPLLE: it gets a slice of the CPU's time every 12600 CPU cycles (SystemTimers DSPCallback,
// DSPLLE::DSP_UpdateRate), running the slice before first (DSPManager::UpdateDSPSlice), and 72
// cycles of it whenever the CPU reads the high half of a mailbox (DSP_MAIL_SLICE: a CPU waiting
// for a mail lets the DSP get on with it).
bool g_dspLleWanted = false;
static int s_lle = -1;             // -1: not decided yet; then 0 / 1
static int s_evtLle = -1;
static int64_t s_lleSlice = 0;     // the CPU cycles the DSP is owed (Dolphin's m_dsp_slice)
static constexpr int64_t kLleUpdateCycles = 12600, kLleMailSlice = 72;
static constexpr int64_t kLleCatchUpMax = 486000 * 8;   // (8 ms of the CPU's time at most in one go)
static uint64_t s_lleTb = 0;       // the guest time the DSP has been given its cycles up to
static constexpr uint16_t kLleControlMask = 0x0C07;   // the DSP's bits of the control register

// The DSP's time is the guest's: what has passed since it was last given its cycles, at the
// CPU's 12 cycles a time-base tick (Dolphin gives it 12600 cycles an event, its events never
// more than a few cycles late). Its event is lazy (kernel/scheduler.h): it runs at the game's
// next event, interrupt check or idle wait instead of waking the game every 26 us, which kept
// the timer thread spinning on a host core; the time it came late is run then too. A CPU
// polling a mailbox gives the DSP its time as well (LleMailSlice), so neither waits for the
// other's next event.
static void LleAccrue()
{
    const uint64_t now = Timebase_Now();
    if (now > s_lleTb)
    {
        s_lleSlice += std::min<int64_t>((int64_t)(now - s_lleTb) * 12, kLleCatchUpMax);
        s_lleTb = now;
    }
}

// How often the lazy event runs the DSP (in time-base ticks): every 100 us of guest time
// instead of every 12600 CPU cycles (26 us). (0.5 ms was cheaper still, but Pikmin's boot run
// then drifted 340 ms from the high-level sound's, sample correlation 0.36; at 100 us it
// matches it, 1.000, as at 26 us.) What it runs is the guest time it is owed
// (LleAccrue), so the DSP keeps the same pace; it only runs in fewer, longer pieces, and the
// CPU's own looks at it (a mailbox read, the audio interface reading a buffer: LleMailSlice,
// LleCatchUp) still bring it up to now first. At 26 us the event alone, ~38,000 a second, was
// most of what the DSP at the instruction level cost: reading the clock, the scheduler, and
// the game's idle loop woken each time (Brawl's boot: SelectThread 11%, the clock 12% of the
// game thread). RECOMP_DSP_EVENT_US sets it (test aid).
static uint64_t LleEventTicks()
{
    static const uint64_t ticks = [] {
        const char* e = getenv("RECOMP_DSP_EVENT_US");
        uint64_t us = e ? std::max(26, atoi(e)) : 100;
        return TB_FREQ * us / 1000000;
    }();
    return ticks;
}

// RECOMP_DSP_EAGER=1 (test aid): the event as before Dec 10 2026, woken on time, 12600 cycles
// each, its lateness taken off the next slice
static const bool s_lleEager = getenv("RECOMP_DSP_EAGER") != nullptr;

// The DSP on a thread of its own (Dolphin's "DSP LLE on thread"): the lazy event hands the
// slice it owes the DSP to that thread (LleRun) and the game goes on, instead of running it on
// the game's thread first. Its time is the same guest time, given in the same slices; only
// where it runs changes, so on a host with cores to spare (phones have 8) the DSP's cost
// leaves the game's thread. Everything else the CPU thread does with the DSP (its mailboxes,
// its control register, catching it up before the audio interface reads a buffer, running it
// ahead while the CPU polls a mailbox, parking it) waits for the slice under way to end first
// (LleJoin), so the DSP's state is only ever touched by one thread at a time; what they share
// while it runs is what the hardware shares, main memory and ARAM. An interrupt the DSP raises
// goes through DSP_RaiseInterrupt above. On by default with 3 or more host cores;
// RECOMP_DSP_THREAD=0 / 1 turns it off / on (test aid).
static bool s_lleThreaded = false;
static std::atomic<int> s_lleJob{ 0 };   // CPU cycles of the slice handed to the thread; 0: idle
                                         // (negative: run ahead up to that many, LleKick)
static std::atomic<bool> s_lleQuit{ false };
static std::atomic<int> s_lleAheadUsed{ 0 };   // what a run ahead on the thread used (LleJoin takes it)
static constexpr int64_t kLleAheadMax = 486000;   // (1 ms of the CPU's time)
static constexpr int64_t kLleAheadPiece = 600;    // (100 DSP cycles)
static const bool s_lleNoAhead = getenv("RECOMP_DSP_NO_AHEAD") != nullptr;

// Runs the DSP ahead in pieces, up to budget CPU cycles, until it waits for the CPU again
// (DSPLLE_Waiting): what it used
static int LleAheadRun(int budget)
{
    return DSPLLE_RunAhead(budget, (int)kLleAheadPiece, DSPLLE_Waiting);
}

static void LleThread()
{
    t_onLleThread = true;
    for (;;)
    {
        s_lleJob.wait(0, std::memory_order_acquire);
        if (s_lleQuit.load()) return;
        const int cycles = s_lleJob.load(std::memory_order_acquire);
        if (cycles > 0) DSPLLE_Update(cycles);
        else if (cycles < 0) s_lleAheadUsed.store(LleAheadRun(-cycles), std::memory_order_relaxed);
        s_lleJob.store(0, std::memory_order_release);
        s_lleJob.notify_all();
    }
}

// The slice under way on the DSP's thread ended (and, with takeIrq, the interrupt it raised is in
// s_control)
static void LleJoin(bool takeIrq = true)
{
    if (!s_lleThreaded) return;
    for (int spin = 0; spin < 2000 && s_lleJob.load(std::memory_order_acquire) != 0; spin++) {}
    if (s_lleJob.load(std::memory_order_acquire) != 0)
    {
        // (a slice that takes over a second: logged once with where the DSP is, for a hang
        // report; the wait goes on in short sleeps instead of one long wait from here on)
        const uint64_t t0 = Platform_PerfCounter(), second = Platform_PerfFrequency();
        static bool logged = false;
        while (int v = s_lleJob.load(std::memory_order_acquire))
        {
            if (Platform_PerfCounter() - t0 < second)
                s_lleJob.wait(v, std::memory_order_acquire);
            else
            {
                if (!logged && (logged = true))
                    LOG_WARN("DSP: its thread has been on one job ({}) for over a second: {}", v, DSPLLE_DebugLine());
                Platform_SleepMs(1);
            }
        }
    }
    s_lleSlice -= s_lleAheadUsed.exchange(0, std::memory_order_relaxed);   // (a run ahead's debt)
    if (takeIrq) TakeThreadIrq();
}

// Runs the DSP for these CPU cycles: on its thread (returns at once), or here
static void LleRun(int cpuCycles)
{
    if (!s_lleThreaded)
    {
        DSPLLE_Update(cpuCycles);
        return;
    }
    LleJoin();
    s_lleJob.store(cpuCycles, std::memory_order_release);
    s_lleJob.notify_one();
}

// The CPU just gave the DSP a mail: it runs ahead of the guest's time now, until it waits for
// the CPU again, as LleMailSlice does for a CPU polling it (the same debt, up to kLleAheadMax, paid back as
// guest time passes). The game's sound answers at once, as our high-level sound does, instead
// of at the DSP's next lazy slice: woken by the timer thread while the game waits for real
// time, those came up to ~1 ms late each, and a sound system that sends the DSP several
// commands an audio frame (Melee's) then missed buffers: the audio interface played the same
// samples again (63-162 times in a 70 s boot run; 0-1 with the eager timing, 0 with ours).
// On the DSP's thread it runs there, and the game goes on. RECOMP_DSP_NO_AHEAD=1: off.
static void LleKick()
{
    if (s_lleEager || s_lleNoAhead) return;
    LleJoin();
    LleAccrue();
    const int64_t budget = std::min<int64_t>(s_lleSlice, kLleCatchUpMax) + kLleAheadMax;
    if (budget < kLleAheadPiece) return;
    if (s_lleThreaded)
    {
        s_lleJob.store(-(int)budget, std::memory_order_release);
        s_lleJob.notify_one();
    }
    else
        s_lleSlice -= LleAheadRun((int)budget);
}

static void LleStopThread()
{
    if (!s_lleThreaded) return;
    LleJoin();
    s_lleThreaded = false;
    s_lleQuit.store(true);
    s_lleJob.store(-1);
    s_lleJob.notify_one();
}

static void LleStartThread()
{
    const char* env = getenv("RECOMP_DSP_THREAD");
    s_lleThreaded = env ? env[0] == '1' : std::thread::hardware_concurrency() >= 3;
    if (s_lleEager) s_lleThreaded = false;   // (the test aid's old timing: on the CPU's thread)
    if (!s_lleThreaded) return;
    std::thread(LleThread).detach();
    std::atexit(LleStopThread);   // (before the DSP's state goes away at exit)
    Sched_AddPollHook(TakeThreadIrq);
    LOG_INFO("DSP: runs on a thread of its own");
}

// Parked: the DSP is waiting for the CPU (DSPLLE_Waiting: in an idle loop polling a mailbox, or
// halted), so the lazy event isn't scheduled and a CPU polling the DSP's mailbox doesn't run it
// or read the clock. Its AX/Zelda microcode spends most of each 5 ms audio frame so, waiting
// for the CPU's next command mail; before, the event still woke the CPU's idle loop every
// 100 us to run it through that loop, and each of the CPU's mailbox polls read the host clock
// (Super Mario Sunshine: the clock was 14% of the busy game thread with recompiled sound, 4%
// with ours). Only the CPU can make it go on: a mail written (0x00/0x02), the control
// register written (an interrupt, a reset, halt), or the DSP's mail read (0x06, which frees
// its outgoing mailbox), and each of those wakes it (LleWake). The time it was parked is time
// it spent in that loop: dropped. RECOMP_DSP_NO_PARK=1 turns it off (test aid).
static bool s_lleParked = false;
static const bool s_lleNoPark = getenv("RECOMP_DSP_NO_PARK") != nullptr;

static void LleWake()
{
    if (!s_lleParked) return;
    s_lleParked = false;
    s_lleTb = Timebase_Now();                     // (its owed time starts again now)
    s_lleSlice = std::min<int64_t>(s_lleSlice, 0);   // (a debt from running ahead stays)
    Sched_ScheduleIn(s_evtLle, LleEventTicks());
}

static void LleEvent(uint64_t, int64_t lateTicks)
{
    if (s_lleEager)
    {
        DSPLLE_Update((int)s_lleSlice);
        s_lleSlice %= 6;
        s_lleSlice += kLleUpdateCycles - std::min<int64_t>(lateTicks * 12, kLleUpdateCycles / 2);
        Sched_ScheduleIn(s_evtLle, kLleUpdateCycles / 12);
        return;
    }
    // (with the DSP's thread the last slice ended first; parking looks at where it left the
    // DSP, so a DSP that ended its slice waiting for the CPU isn't given another)
    LleJoin();
    if (s_lleThreaded && !s_lleNoPark && DSPLLE_Waiting())
    {
        s_lleParked = true;   // (LleWake schedules it again)
        return;
    }
    LleAccrue();
    if (s_lleSlice > 0)   // (not while it is ahead of the guest's time: LleMailSlice)
    {
        LleRun((int)s_lleSlice);   // everything it is owed
        s_lleSlice %= 6;
    }
    if (!s_lleThreaded && !s_lleNoPark && DSPLLE_Waiting())
    {
        s_lleParked = true;
        return;
    }
    Sched_ScheduleIn(s_evtLle, LleEventTicks());
}

// The DSP at the instruction level brought up to the guest's time now (its event is lazy: up to
// ~1 ms behind): before the audio interface reads a buffer the DSP may still be writing
static void LleCatchUp()
{
    if (s_lle != 1 || s_lleEager || s_lleParked) return;
    LleJoin();
    LleAccrue();
    if (s_lleSlice > 0)
    {
        DSPLLE_Update((int)s_lleSlice);
        s_lleSlice %= 6;
    }
}

// ---- The native sound layer (docs/fully-native.md, 2b): a sound program with a native mixer
// is mixed by it, as a PC port mixes its sound, with no DSP running beside the game: Nintendo's
// AX (GameCube and Wii versions, audio/ax*.cpp) and JAudio's DAC microcode ("Zelda",
// hw/dsp_zelda.cpp), both ported from Dolphin's high-level versions and mixing in C++. Only a
// program with none (MusyX, a game's own) runs on the emulated DSP, recompiled. The DSP beside
// the game is a second processor whose timing against the game is emulated, and that timing
// was where recompiled sound went wrong: answering the game's mails at once (Melee's stale
// audio) made Call of Duty 2: Big Red One and Spider-Man 2 stop at boot in up to a third of
// their runs, with the memory card library waiting forever; both play with the native mixers.

// The checksum the microcode table is keyed on (Dolphin's Ector CRC): each byte is folded in
// with an exclusive-or, then the 32-bit value turns left by 3
static uint32_t EctorCrc(const uint8_t* data, size_t len)
{
    uint32_t crc = 0;
    for (size_t i = 0; i < len; i++)
    {
        crc ^= data[i];
        crc = (crc << 3) | (crc >> 29);
    }
    return crc;
}

// The native mixer for a microcode (its Ector CRC), as Dolphin's UCodeFactory picks its
// high-level versions: nullptr if there is none
static const char* NativeMixerFor(uint32_t crc)
{
    if (DSPZelda_Version(crc)) return "JAudio DAC (Zelda)";
    switch (crc)
    {
    // GameCube AX (Dolphin: AXUCode)
    case 0x3ad3b7ac: case 0x3daf59b9: case 0x4e8a8b21: case 0x07f88145: case 0xe2136399: case 0x3389a79e:
        return "AX (GameCube)";
    // Wii AX (Dolphin: AXWiiUCode)
    case 0x2ea36ce6: case 0x5ef56da3: case 0x347112ba: case 0xfa450138: case 0xadbc06bd: case 0x4cc52064:
    case 0xd9c4bf34: case 0x7699af32:
        return "AX (Wii)";
    default: return nullptr;
    }
}

// Whether the game's sound program has a native mixer, from the microcodes earlier sessions
// saved (dsp_ucode/, audio/dsp_ucode_store.h): 1 one of them has (its CRC and mixer out), 0
// they were saved and none has, -1 none saved yet (the native path runs the first session and
// saves it: hw/dsp.cpp HandleMail, which takes every microcode it doesn't know for AX)
// Whether a saved sound program (dsp_ucode/*.bin) has a native mixer: one that has doesn't need
// to be recompiled into the game's library (cpu/build_queue.cpp)
bool DSP_HasNativeMixer(const std::string& binPath)
{
    std::ifstream f(binPath, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return !bytes.empty() && NativeMixerFor(EctorCrc(bytes.data(), bytes.size())) != nullptr;
}

static int NativeMixerForGame(uint32_t* crc, const char** mixer)
{
    namespace fs = std::filesystem;
    if (Disc_DataDir().empty()) return -1;
    const fs::path dir = fs::path(Disc_DataDir()) / "dsp_ucode";
    std::error_code ec;
    int found = -1;
    for (const auto& e : fs::directory_iterator(dir, ec))
    {
        if (e.path().extension() != ".bin") continue;
        std::ifstream f(e.path(), std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (bytes.empty()) continue;
        const uint32_t c = EctorCrc(bytes.data(), bytes.size());
        if (const char* m = NativeMixerFor(c))
        {
            *crc = c;
            *mixer = m;
            return 1;
        }
        found = 0;
    }
    return found;
}

static bool Lle()
{
    if (s_lle >= 0) return s_lle != 0;
    // Which of the DSP's two paths: the native mixers (high-level, hw/dsp.cpp HandleMail) or
    // the DSP at the instruction level (audio/dsp_lle), running the game's microcode recompiled
    // (or interpreted, until a build has it). RECOMP_DSP_LLE=1 / 0
    // (test aid) and the games Dolphin runs with DSPHLE = False (g_dspLleWanted, main.cpp)
    // decide by themselves; otherwise the native sound layer comes first (RECOMP_DSP_NATIVE=0,
    // a test aid, turns it off: the DSP's own program whenever its build has it, as before).
    const char* env = getenv("RECOMP_DSP_LLE");
    const char* nativeEnv = getenv("RECOMP_DSP_NATIVE");
    uint32_t crc = 0;
    const char* mixer = nullptr;
    const int native = nativeEnv && *nativeEnv == '0' ? 0 : NativeMixerForGame(&crc, &mixer);
    bool want;
    if (env || g_dspLleWanted)
        want = g_dspLleWanted;
    else if (native != 0)
    {
        want = false;
        if (native > 0) LOG_INFO("DSP: native sound: the game's sound program (crc {:08x}) is mixed by the native {} mixer", crc, mixer);
        else LOG_INFO("DSP: native sound (the game's sound program isn't known yet: it is saved this session)");
    }
    else
    {
        // no native mixer for its program: the DSP runs it, recompiled when the game's library
        // has it, interpreted until then (the next build recompiles it: cpu/build_queue.cpp).
        // (Until Dec 11 2026 the "Recompiled sound" setting decided this, and with it off, or
        // with nothing recompiled yet, the AX mixer played a program it doesn't fit)
        want = true;
        LOG_INFO("DSP: the game's own sound program, {} (no native mixer for it)",
                 DSPLLE_GameProgramCount() > 0 ? "recompiled" : "interpreted until a build has it");
    }
    s_lle = want && DSPLLE_Init(!g_isGameCube);
    if (s_lle)
    {
        LleStartThread();
        s_lleSlice = kLleUpdateCycles;
        s_lleTb = Timebase_Now();
        Sched_ScheduleIn(s_evtLle, s_lleEager ? kLleUpdateCycles / 12 : LleEventTicks());
    }
    return s_lle != 0;
}

// a read of a mailbox's high half: the DSP gets a little of its time first
// A CPU polling a mailbox for the DSP (its reply, or that it took the CPU's mail) with the DSP's
// time all used: the DSP runs ahead of the guest's time, in pieces, until what the CPU waits for
// is there (up to kLleAheadMax of the CPU's time ahead, paid back as guest time passes: the
// debt is a negative s_lleSlice, LleAccrue fills it before the DSP gets more). The DSP does
// the same work, only sooner; the CPU stops spinning on the mailbox, polling it again and
// again (Star Wars: The Clone Wars: 163,000 DSP register reads a second) while the DSP's time
// came in at the guest's pace. Our high-level sound answers at once; this answers as soon as
// the DSP's own code has. RECOMP_DSP_NO_AHEAD=1 turns it off (test aid).
static void LleMailSlice(bool dspMailbox)
{
    if (s_lleParked) return;   // (waiting for the CPU: reading a mailbox's high half changes nothing)
    LleJoin();
    if (!s_lleEager) LleAccrue();
    if (s_lleSlice > kLleMailSlice)
    {
        DSPLLE_Update((int)kLleMailSlice);
        s_lleSlice -= kLleMailSlice;
        return;
    }
    if (s_lleEager || s_lleNoAhead) return;
    // (the DSP's mail has its top bit set when there is one; the CPU's, until the DSP took it)
    const auto ready = dspMailbox ? +[] { return (DSPLLE_ReadMailHigh(false) & 0x8000) != 0; }
                                  : +[] { return (DSPLLE_ReadMailHigh(true) & 0x8000) == 0; };
    // (whole pieces while the slice is above -kLleAheadMax: the last one may go past it)
    const int64_t pieces = (s_lleSlice + kLleAheadMax + kLleAheadPiece - 1) / kLleAheadPiece;
    if (pieces > 0) s_lleSlice -= DSPLLE_RunAhead((int)(pieces * kLleAheadPiece), (int)kLleAheadPiece, ready);
}

// ------------------------------------------------------------------ microcode stand-ins (high level)
// What the high-level DSP is running: its boot ROM, the init microcode, AX, or JAudio's "Zelda"
enum class UCode { ROM, INIT, AX, ZELDA };
static UCode s_ucode{ UCode::ROM };   // until a microcode is booted, the boot ROM answers
// the boot ROM's upload parameters: the parameter mail it waits a value for (0: none), then the
// microcode's place in RAM, its byte length, where it goes in IMEM and where it starts
static uint32_t s_romNextParameterId = 0;
static uint32_t s_romRamAddressSrc = 0;
static uint16_t s_romLengthBytes = 0;
static uint16_t s_romIramAddrDst = 0;
static uint16_t s_romStartPcEntry = 0;
// AX's mail state: the size of the next command list, its address, then the task mail
enum class AXMail { CmdListSize, CmdlistAddrMail, NextTask };
static AXMail s_axState = AXMail::CmdListSize;
static uint16_t s_axCmdlistSizeLatched = 0;
static bool s_axUploading = false;    // the game is sending a new microcode's boot mails
static int s_axUploadMails = 0;       // ... how many so far

// The native sound layer's step 3 (docs/fully-native.md 2b): an audio frame without the DSP task.
// On the hardware the DSP mixes a frame, then tells the CPU it is done with a mail and an
// interrupt (AX: DSP_YIELD; JAudio's "Zelda" microcode: DSP_FRAME_END), and the game's DSP task
// manager (__DSPHandler) answers "continue" (AX: and calls the AX task's resume callback, which
// marks AX ready for its next frame). The native mixers mix the frame the moment its last mail
// arrives, so when that mail comes through the DSP library's native call (DSP_SendMail with
// direct: native_dsp.cpp) the frame ends there, as if the task manager had answered "continue",
// and for AX the caller runs the resume callback. The task manager answers "continue" only while
// the sound task is the only one: once the game adds another DSP task (DSP_TaskAdded: AX's own
// is the first DSPAddTask; JAudio adds its own with DSPAddPriorTask instead) every frame goes
// through the task manager again, which then has to see each frame end to switch tasks.
// Only with RECOMP_AX_DIRECT=1 since Dec 12 2026 (below); =0 also turns off the native answer
// to the frame's end (DSP_TakeYield).
static bool s_direct = false;          // inside DSP_SendMail with direct
static bool s_frameDone = false;       // ... and that mail ended an AX frame
static bool s_axResume = false;        // ... and the caller can run AX's resume callback
static bool s_skipSync = false;        // ... and the Wii microcode's DSP_SYNC needs no answer
static int s_tasksAdded = 0;           // the game's DSPAddTask calls
// Off unless RECOMP_AX_DIRECT=1 (Dec 12 2026): the resume callback run inside the game's own call
// that sent the mail runs AX's user callback (AXRegisterCallback) there too, where on the
// hardware it runs later from the DSP's interrupt. Star Wars: The Clone Wars' sound engine
// stopped at boot waiting for it. The frame's end is answered natively from the interrupt
// instead (DSP_TakeYield), which keeps that order.
static const bool s_directOff = !(getenv("RECOMP_AX_DIRECT") && !strcmp(getenv("RECOMP_AX_DIRECT"), "1"));
static const bool s_nativeYieldOff = getenv("RECOMP_AX_DIRECT") && !strcmp(getenv("RECOMP_AX_DIRECT"), "0");
static uint64_t s_directFrames = 0;
// The Wii's AX microcode also tells the CPU when it has written a frame's output (DSP_SYNC, a
// mail and an interrupt: audio/ax.cpp OutputSamples). The game's task manager answers it by
// calling the sound task's request callback; when that does nothing (none, or a lone blr as
// AX's own: DSP_SendMail's skipSync) it is left out of a frame that ends without the task manager
static bool s_inDirectAxFrame = false;
bool DSP_InDirectAxFrame() { return s_inDirectAxFrame; }
void DSP_TaskAdded() { s_tasksAdded++; }
bool DSP_DirectFrameEnd()
{
    // (JAudio: only its own task, which isn't added by DSPAddTask)
    if (!s_direct || s_tasksAdded > 0) return false;
    s_directFrames++;
    return true;
}

// Switch the high-level DSP to another microcode and run that one's start-up. Unlike Dolphin, a
// DSP interrupt that is scheduled or already raised is dropped with the mails: Spider-Man (2002)
// resets the DSP before each movie with interrupts off, and a stale interrupt left over from
// before then sent its handler looking for a mail that never came.
static void SetUCode(UCode u)
{
    Sched_Cancel(s_evtGenDspInterrupt);
    if (s_control & CTL_DSP)
    {
        s_control &= ~CTL_DSP;
        UpdateInterrupts();
    }
    s_mails.clear();
    s_ucode = u;
    switch (u)
    {
    case UCode::ROM:
        s_romNextParameterId = 0;
        DSP_PushMail(0x8071FEED, false, 0);   // the boot ROM says it is ready
        break;
    case UCode::INIT:
        DSP_PushMail(0x80544348, false, 0);
        break;
    case UCode::AX:
        s_axState = AXMail::CmdListSize;
        s_axUploading = false;
        AX_Reset();
        DSP_PushMail(0xDCD10000, true, 0);    // DSP_INIT
        break;
    case UCode::ZELDA:
        break;
    }
}

// The boot ROM was given a microcode's start pc: work out which microcode it is and hand over to
// its stand-in (Zelda for the games that run JAudio's, AX for everything else)
static void RomBootUCode()
{
    const bool inRam = PhysRangeOk(s_romRamAddressSrc, s_romLengthBytes);
    const uint8_t* code = inRam ? PhysPtr(s_romRamAddressSrc) : nullptr;
    const uint32_t crc = inRam ? EctorCrc(code, s_romLengthBytes) : 0;
    if (const char* games = DSPZelda_Version(crc))
    {
        if (inRam) DspUcode_Save(code, s_romLengthBytes, s_romIramAddrDst);
        LOG_INFO("DSP: microcode at {:08x} ({} bytes, crc {:08x}) goes to the JAudio (Zelda) stand-in: {}",
                 s_romRamAddressSrc, s_romLengthBytes, crc, games);
        s_mails.clear();
        s_ucode = UCode::ZELDA;
        DSPZelda_Start(crc);
        return;
    }
    LOG_INFO("DSP: microcode at {:08x} ({} bytes, crc {:08x}) goes to the AX stand-in", s_romRamAddressSrc, s_romLengthBytes, crc);
    // (kept on disk so the fully native builds can recompile it)
    if (inRam) DspUcode_Save(code, s_romLengthBytes, s_romIramAddrDst);
    AX_SetUCodeCRC(crc);
    SetUCode(UCode::AX);
}

// The boot ROM: a 0x80F3xxxx mail names a parameter, the mail after it is its value; the start
// pc boots the upload. Anything else is answered 0xFEEExxxx.
static void RomHandleMail(uint32_t mail)
{
    if (!s_romNextParameterId)
    {
        constexpr uint32_t parameterMailPrefix = 0x80F3;
        constexpr uint32_t romReplyPrefix = 0xFEEE0000;
        const uint32_t mailTopHalf = mail >> 16;
        if (mailTopHalf == parameterMailPrefix)
        {
            s_romNextParameterId = mail;   // its value arrives in the next mail
            return;
        }
        const uint32_t replyMail = romReplyPrefix | (mail & 0xFFFFu);
        DSP_PushMail(replyMail, false, 0);
        return;
    }
    switch (s_romNextParameterId)
    {
    case 0x80F3A001: s_romRamAddressSrc = mail; break;
    case 0x80F3A002: s_romLengthBytes = (uint16_t)mail; break;
    case 0x80F3C002: s_romIramAddrDst = (uint16_t)mail; break;
    case 0x80F3D001:
        s_romStartPcEntry = (uint16_t)mail;
        RomBootUCode();
        return;   // (the parameter stays as it is: the microcode has changed under it)
    default: break;
    }
    s_romNextParameterId = 0;
}

// AX: a command list (its size, then its address), then the task mail that says what comes next
static void AxHandleMail(uint32_t mail)
{
    if (s_axUploading)
    {
        // the game is booting another microcode through AX's upload: no stand-in for it, so
        // after its boot mails AX tells the game it has resumed and stays
        if (++s_axUploadMails >= 10)
        {
            s_axUploading = false;
            LOG_WARN("DSP: the game switched to another microcode; that is not supported, the AX stand-in stays");
            DSP_PushMail(0xDCD10001, true, 0);   // DSP_RESUME
        }
        return;
    }
    switch (s_axState)
    {
    case AXMail::CmdListSize:
        if ((mail >> 16) == 0xBABE)
        {
            s_axCmdlistSizeLatched = (uint16_t)mail;
            s_axState = AXMail::CmdlistAddrMail;
        }
        else
            LOG_WARN("DSP: AX expected a command list size, got mail {:08x}", mail);
        break;
    case AXMail::CmdlistAddrMail:
    {
        // a frame that can end right here, without the yield mail (the native sound layer's
        // step 3): the caller runs the resume callback, the game has no other DSP task, and
        // direct frames are on
        const bool direct = s_axResume && s_tasksAdded <= 1 && s_direct;
        s_inDirectAxFrame = direct && s_skipSync;
        AX_ProcessCommandList(mail, s_axCmdlistSizeLatched);
        s_inDirectAxFrame = false;
        if (direct)
        {
            s_axState = decltype(s_axState)::CmdListSize;   // a new list starts with the next mail
            s_frameDone = true;
            s_directFrames++;
            break;
        }
        // DSP_YIELD, 2500 GameCube CPU cycles later in ticks plus a margin (Star Wars: The Clone
        // Wars hangs at boot when it comes sooner)
        DSP_PushMail(0xDCD10002, true, 2500 * TB_FREQ / 486000000 + 50);
        s_axState = AXMail::NextTask;
        break;
    }
    case AXMail::NextTask:
        switch (mail & 0xFFFF)   // (the CDD1 prefix is not checked, as the microcode doesn't)
        {
        case 0:   // resume
            DSP_PushMail(0xDCD10001, true, 0);   // DSP_RESUME
            s_axState = AXMail::CmdListSize;
            break;
        case 1:   // new microcode
            s_axUploading = true;
            s_axUploadMails = 0;
            s_axState = AXMail::CmdListSize;
            break;
        case 2:   // reset
            SetUCode(UCode::ROM);
            break;
        case 3:   // continue
            s_axState = AXMail::CmdListSize;
            break;
        default:
            LOG_WARN("DSP: AX got an unknown task mail {:08x}", mail);
            break;
        }
        break;
    }
}

// A whole mail from the CPU, to the microcode running
static void HandleMail(uint32_t mail)
{
    switch (s_ucode)
    {
    case UCode::ROM: RomHandleMail(mail); break;
    case UCode::INIT: break;   // (the init microcode takes no mails)
    case UCode::ZELDA:
        switch (DSPZelda_HandleMail(mail))
        {
        case DSPZeldaResult::NewUCode:
            // the next microcode comes through the boot ROM's mails, without its greeting
            s_ucode = UCode::ROM;
            s_romNextParameterId = 0;
            break;
        case DSPZeldaResult::Reset: SetUCode(UCode::ROM); break;
        case DSPZeldaResult::None: break;
        }
        break;
    case UCode::AX: AxHandleMail(mail); break;
    }
}

// a GameCube's audio RAM, made on first use (Wii games never touch it)
uint8_t* DSP_ARAM()
{
    static std::vector<uint8_t> aram;
    if (aram.empty()) aram.resize(kAramSize);
    return aram.data();
}

// ARAM DMA registers: main memory address, ARAM address, count (bit 31: 1 = ARAM to main memory)
static uint32_t s_aramMM = 0, s_aramAR = 0, s_aramCount = 0;
static uint16_t s_aramSize = 0;       // AR_INFO (0x12)
static uint16_t s_aramModeReg = 0;    // AR_MODE (0x16)
static uint16_t s_aramRefreshReg = 0; // AR_REFRESH (0x1A)
// The audio DMA: the start address the game wrote, its control (bit 15 on, bits 0-14 the length
// in 32-byte blocks), and the buffer playing now (latched from those when it started)
static uint32_t s_aiDmaStart = 0;
static uint16_t s_aiDmaCtrl = 0;
static uint32_t s_aiDmaBlocksLeft = 0;   // blocks of the buffer playing now
static uint32_t s_aiCurAddr = 0;         // ... and its address
static uint32_t s_aiSampleRate{ 32000 };  // the audio DMA's rate, until AIDFR picks another
static uint64_t s_aiNextTb = 0;          // when the playing buffer ends
static uint64_t s_aiBufStartTb = 0;      // when it started
static int s_evtAidStart = -1;   // the AID interrupt right after the DMA is turned on

// The audio DMA's blocks left (0x3A), as Dolphin's (HW/DSP.cpp AUDIO_DMA_BLOCKS_LEFT): its
// count goes down one 32-byte block (8 stereo samples) at a time as the buffer plays, and the
// register shows it zero-based ("DreamMix World Fighters will hang if it never reaches
// zero"). Ours plays a whole buffer at once at its end (AIDmaEvent), so the count is worked
// out from the time since the buffer started: N blocks read N-1 at its start, 0 for its last.
static uint16_t AIBlocksLeft()
{
    if (!(s_aiDmaCtrl & 0x8000) || !s_aiDmaBlocksLeft) return 0;
    const uint64_t now = Timebase_Now();
    uint64_t played = now > s_aiBufStartTb ? (now - s_aiBufStartTb) * s_aiSampleRate / (8 * TB_FREQ) : 0;
    return played + 1 >= s_aiDmaBlocksLeft ? 0 : (uint16_t)(s_aiDmaBlocksLeft - 1 - played);
}

// The 32-byte blocks of the buffer playing now that the DMA has already read (the time since
// it started, as AIBlocksLeft; at most the whole buffer, which can wait for the game a little
// past its end: AIWaitForGame)
static uint32_t AIBlocksPlayed()
{
    if (!s_aiDmaBlocksLeft) return 0;
    const uint64_t now = Timebase_Now();
    uint64_t played = now > s_aiBufStartTb ? (now - s_aiBufStartTb) * s_aiSampleRate / (8 * TB_FREQ) : 0;
    return (uint32_t)std::min<uint64_t>(played, s_aiDmaBlocksLeft);
}

static void LleCatchUp();

// The AI's clock (Dolphin: SystemTimers.cpp AudioDMACallback runs HW/DSP.cpp UpdateAudioDMA
// once per 32-byte block at the AID rate). The output gets one stream at the AI rate, as
// Dolphin's:
//  - while the audio DMA is off: zeros (UpdateAudioDMA sends 8 zero samples a block when the
//    DMA isn't enabled). So the output doesn't go idle and run dry ("underruns") between a
//    game's AIStopDMA and its next AIStartDMA (the Ocarina multi-pack's emulator stops the DMA
//    after each of its menu sounds), nor before a game's first AIStartDMA.
//  - while it plays a long buffer (over 10 ms): the blocks read so far. Otherwise ours hands a
//    buffer over at its end (AIDmaEvent), so a long one (the multi-pack's menu sounds, ~130 ms
//    each) left a gap as long as itself, where the output ran dry, and then came at once as
//    one of the output's queued buffers, with its 8-buffer cap then filled by the 10 ms
//    batches behind it ("drops"). Buffers of 10 ms or less (AX's 5 ms frames) still go whole
//    at their end: the output gathers 10 ms batches anyway.
// What each push sends is worked out from the time (the zero frames owed since the DMA stopped;
// the blocks played since the buffer started), so the clock's own lateness doesn't change it,
// and no stretch of time is sent twice: a stop sends the blocks played up to it (Write16 0x36)
// and the zeros count from it; a start sends the zeros owed up to it and the buffer counts from
// it. The clock ticks every 5 ms, against its last deadline like AIDmaEvent, and only while it
// has work: it rests while the DMA plays short buffers (AIClockEvent), so for those (most
// games, all the time) the scheduler has the same events as before the clock. Ticking through
// them too (d24b575, where a tick then did nothing) went with 9-12 repeats per 40 s run in Rogue
// Squadron III instead of 6-7 (its buffers are AX's 5 ms frames: a tick every AIDmaEvent's
// period, likely in the way of the AIWaitForGame wait, which needs the game's AID handler to run
// between two buffer ends).
static int s_evtAIClock = -1;
static uint64_t s_aiClockNextTb = 0;
static bool s_aiClockOn = false;        // the clock's event is scheduled
static uint64_t s_aiOffTb = 0;          // when the DMA was turned off (or the rate changed while off)
static uint64_t s_aiZeroFrames = 0;     // the zero frames sent (or skipped) since then
static uint32_t s_aiPushedBlocks = 0;   // the blocks of the buffer playing now already sent
static uint64_t AIClockTicks() { return TB_FREQ / 200; }   // (5 ms; TB_FREQ is set per console at boot)
static const uint8_t s_aiZeros[48000 / 200 * 4] = {};   // (5 ms at the higher rate)

// a long buffer: more than 10 ms (sent as it plays, not at its end)
static bool AIBufferIsLong() { return (uint64_t)s_aiDmaBlocksLeft * 8 * 100 > s_aiSampleRate; }

// the blocks of the buffer playing now from the last one sent up to upTo
static void AIPushBlocks(uint32_t upTo)
{
    if (upTo <= s_aiPushedBlocks) return;
    const uint32_t from = s_aiCurAddr + s_aiPushedBlocks * 32, bytes = (upTo - s_aiPushedBlocks) * 32;
    s_aiPushedBlocks = upTo;
    if (!PhysRangeOk(from, bytes)) return;   // (the game's buffer: outside RAM there is nothing to play)
    LleCatchUp();   // (the DSP's lazy slices: its work up to now is in RAM)
    AudioOut_PushDSP(PhysPtr(from), bytes, s_aiSampleRate);
}

// the DMA is off from now: zeros count from here
static void AIStopped()
{
    s_aiOffTb = Timebase_Now();
    s_aiZeroFrames = 0;
}

// the zeros owed for the time the DMA has been off, up to now (after a stall of over 100 ms the
// rest is skipped, as AIDmaEvent resyncs, rather than sent in a burst the output would drop)
static void AIPushZeros()
{
    const uint64_t now = Timebase_Now();
    if (now <= s_aiOffTb) return;
    const uint64_t total = (now - s_aiOffTb) * s_aiSampleRate / TB_FREQ;
    if (total <= s_aiZeroFrames) return;
    uint64_t owed = total - s_aiZeroFrames;
    if (owed > s_aiSampleRate / 10)
    {
        s_aiZeroFrames += owed - s_aiSampleRate / 200;
        owed = s_aiSampleRate / 200;
    }
    s_aiZeroFrames += owed;
    while (owed)
    {
        const uint32_t n = (uint32_t)std::min<uint64_t>(owed, sizeof(s_aiZeros) / 4);
        AudioOut_PushDSP(s_aiZeros, n * 4, s_aiSampleRate);
        owed -= n;
    }
}

static void AIClockEvent(uint64_t, int64_t)
{
    if (!(s_aiDmaCtrl & 0x8000)) AIPushZeros();
    else if (AIBufferIsLong()) AIPushBlocks(AIBlocksPlayed());
    else
    {
        // a short buffer goes whole at its end (AIDmaEvent): the clock rests until a stop or a
        // long buffer starts it again (AIClockStart)
        s_aiClockOn = false;
        return;
    }
    s_aiClockNextTb += AIClockTicks();
    const uint64_t now = Timebase_Now();
    if (s_aiClockNextTb + TB_FREQ / 10 < now) s_aiClockNextTb = now + AIClockTicks();   // (resync after a long stall)
    Sched_ScheduleAt(s_evtAIClock, s_aiClockNextTb);
}

// the clock ticks from now (when it isn't already): the DMA is off, or plays a long buffer
static void AIClockStart()
{
    if (s_aiClockOn) return;
    s_aiClockOn = true;
    s_aiClockNextTb = Timebase_Now() + AIClockTicks();
    Sched_ScheduleAt(s_evtAIClock, s_aiClockNextTb);
}

// The audio DMA waits for the game. Each buffer's end restarts the DMA at the address the game
// last wrote (0x30/0x32), and raises the AID interrupt, whose handler writes the next buffer's
// address. On the console the CPU takes that interrupt within microseconds. Here the clock is
// the PC's, so when the game's thread is held up (the PC busy, or the game in a stretch with
// interrupts off: Rogue Squadron III's page swaps) the interrupt can wait a whole buffer, or
// a late event fires twice in a row; either way the DMA restarts at the address it just
// played and the same 5 ms play again, an audible stutter (Rogue Squadron III: 15-40 every 5
// seconds in its menus, with either sound path; 0-6 with the wait). So when the DMA would play the same buffer again (no
// new address written) while the last AID interrupt is still pending (enabled and not yet
// acknowledged by the game's handler), the buffer's end waits for the handler, in
// steps of a quarter millisecond, up to one buffer's time; the next deadline stays where it
// was, so the rate doesn't drift. The PC's audio output holds more than that, so the wait is
// not heard. Like a PC port's audio callback, which takes the next buffer when the game has
// made it. Games that poll instead of taking the interrupt (AID masked) are not waited for.
static uint64_t s_aiWaited;   // ticks this buffer's end has waited so far
static bool AIWaitForGame()
{
    const uint64_t bufTicks = (uint64_t)s_aiDmaBlocksLeft * 32 / 4 * TB_FREQ / s_aiSampleRate;
    const uint64_t step = TB_FREQ / 4000;
    if (s_aiDmaStart == s_aiCurAddr && (s_control & CTL_AID) && (s_control & CTL_AID_MASK) && s_aiWaited + step <= bufTicks)
    {
        s_aiWaited += step;
        Sched_ScheduleIn(s_evtAIDma, step);
        return true;
    }
    s_aiWaited = 0;
    return false;
}

// The playing audio buffer has ended: it goes to the output, the next one starts from the
// registers, and the AID interrupt tells the game
static void AIDmaEvent(uint64_t, int64_t)
{
    if (!(s_aiDmaCtrl & 0x8000)) return;   // (the DMA was turned off meanwhile)
    if (AIWaitForGame()) return;   // (the game hasn't taken the last buffer's interrupt yet)
    LleCatchUp();   // (the DSP's lazy slices: it has done its work up to now before the buffer is read)
    // (the length of the buffer that was playing, latched when it started: the game may have
    // written the next buffer's length since, as the Ocarina multi-pack's emulator does
    // while one plays. Dolphin, HW/DSP.cpp: the registers are only "autoloaded" when the
    // current transfer ends)
    uint32_t len = s_aiDmaBlocksLeft * 32;
    // (the game's buffer: outside RAM there is nothing to play)
    if (!PhysRangeOk(s_aiCurAddr, len)) len = 0;
    // The repeat diagnostic (g_audioRepeats, one of the audio watchdog's counters)
    {
        // Counted when a buffer ends whose content equals the previous buffer's. That matters
        // because the game's mixer then did not produce fresh samples in time, and a console
        // would have played the old ones again. A near-silent buffer is left out: one whose
        // samples all lie between -256 and +256 (about -42 dBFS), since mixers tend to leave
        // -1/0 noise or a slight DC offset from their filters where exact zeros would be
        // (Rogue Squadron III's title menu, between its music: samples of -93 to -16), and
        // identical quiet blocks are inaudible: Brawl's first boot counted 385 of its 390
        // "repeats" from blocks of only -1 and 0 while it made its saves, and Rogue Squadron
        // III's menu 618 every 5 seconds, which read as stutter (or the sound stopping) that
        // wasn't there.
        extern int g_audioRepeats;
        static uint64_t lastHash = 0;
        const uint8_t* p = PhysPtr(s_aiCurAddr);
        // FNV-1a over the buffer, a 32-bit word at a time
        uint64_t h = 1469598103934665603ull;
        for (uint32_t i = 0; i + 4 <= len; i += 4)
        {
            uint32_t w;
            std::memcpy(&w, p + i, 4);
            h = (h ^ w) * 1099511628211ull;
        }
        bool quiet = true;   // (cleared below by any sample louder than +-256)
        for (uint32_t i = 0; i + 1 < len && quiet; i += 2)
        {
            const int16_t v = (int16_t)(p[i] << 8 | p[i + 1]);   // (big-endian samples)
            quiet = v >= -256 && v <= 256;
        }
        if (h == lastHash && !quiet) g_audioRepeats++;
        lastHash = h;
    }
    // (the blocks not sent yet: the whole buffer, or the rest of a long one, sent as it played:
    // AIClockEvent)
    AIPushBlocks(len / 32);
    s_aiPushedBlocks = 0;   // (the next buffer: none of it sent yet)
    // the next buffer: the address the game wrote last and the length in the control register
    s_aiCurAddr = s_aiDmaStart;
    constexpr uint16_t blockCountField = 0x7FFF;   // control bits 0-14
    s_aiDmaBlocksLeft = s_aiDmaCtrl & blockCountField;
    if (AIBufferIsLong()) AIClockStart();   // (a long one is sent as it plays)
    // AID: the game can queue the buffer after this one
    s_control |= CTL_AID;
    UpdateInterrupts();
    // the next completion: when the buffer starting now (its own length) has played
    // (counted from the last deadline, not from now, so the events' lateness doesn't add up and
    // the game's mixing keeps the output's pace; a stall of over 0.1 s starts again from now)
    constexpr uint64_t blockBytes = 32, stereoFrameBytes = 4, emptyBufferTicks = 1000;
    const uint64_t bufferFrames = uint64_t{ s_aiDmaBlocksLeft } * blockBytes / stereoFrameBytes;
    const uint64_t ticks = bufferFrames * TB_FREQ / s_aiSampleRate;
    s_aiNextTb += ticks != 0 ? ticks : emptyBufferTicks;
    const uint64_t nowTb = Timebase_Now();
    if (s_aiNextTb + TB_FREQ / 10 < nowTb) s_aiNextTb = nowTb + ticks;   // (an empty buffer: now)
    s_aiBufStartTb = s_aiNextTb - (ticks ? ticks : 1000);   // (the new buffer's start: AIBlocksLeft)
    Sched_ScheduleAt(s_evtAIDma, s_aiNextTb);
}

// a DSP interrupt raised after its mail's delay
static void GenerateDspInterruptEvent(uint64_t, int64_t)
{
    s_control |= CTL_DSP;
    UpdateInterrupts();
}

// the AID interrupt shortly after the audio DMA was turned on (the 0x36 write)
static void AidStartEvent(uint64_t, int64_t)
{
    s_control |= CTL_AID;
    UpdateInterrupts();
}

// The end of an ARAM DMA (GameCube): the transfer is no longer busy and ARINT is raised.
static void AramDmaEvent(uint64_t, int64_t)
{
    s_control &= ~CTL_DMA_STATE;
    s_control |= CTL_ARAM;
    UpdateInterrupts();
}

void DSP_SetAISampleRate(uint32_t rate)
{
    // (while the DMA is off: the zeros owed at the old rate, then counted again at the new one)
    if (rate != s_aiSampleRate && !(s_aiDmaCtrl & 0x8000))
    {
        AIPushZeros();
        s_aiSampleRate = rate;
        AIStopped();
        return;
    }
    s_aiSampleRate = rate;
}

// (audio/native_dsp.cpp: the OS's boot of the DSP, which waits for its ARAM copies by polling
// the control register; natively the copy is finished at once instead)
void DSP_AramDmaFinish()
{
    if (!(s_control & CTL_DMA_STATE)) return;
    Sched_Cancel(s_evtAramDma);
    AramDmaEvent(0, 0);
}
bool DSP_LleActive() { return Lle(); }

// (the DSP library's mail functions natively, dsp.h: the register handlers below, in the order
// the game's own functions access the registers, so both DSP paths behave exactly as they do
// for the game's register accesses)
// The DSP_YIELD that ends an AX frame, answered natively (audio/native_irq.cpp, from the OS's
// dispatcher where the game takes the DSP's interrupt): for a sound task whose resume callback
// can't run where the frame's last mail is sent (MusyX's, TTYD's: native_dsp.cpp), the frame
// still ends with the mail and the interrupt, but the game's task manager (__DSPHandler) is
// done here, as it does it for the only task: acknowledge the interrupt, take the mail, answer
// DSP_MAIL_CONTINUE; the caller then calls the task's resume callback in an exception context.
static uint32_t s_soundTaskAddr = 0;
static uint64_t s_nativeYields = 0;
void DSP_SetSoundTask(uint32_t task) { s_soundTaskAddr = task; }
uint64_t DSP_NativeYields() { return s_nativeYields; }
// A program loaded after boot (Call of Duty 2's levels) runs its own DSPInit and AXInit, so its
// task manager starts empty and its first DSPAddTask is its sound task again. Without this the
// old program's task stayed counted: the new one's AX task made two "added" (s_tasksAdded > 1),
// and every AX frame end went through the game's __DSPHandler again (the "irq DSP" line)
void DSP_ProgramSwitched()
{
    s_tasksAdded = 0;
    s_soundTaskAddr = 0;
}
uint32_t DSP_TakeYield(uint32_t* callbackOffset)
{
    // (only the AX microcode's frame end, the game's one task, the high-level DSP)
    if (!s_soundTaskAddr || s_tasksAdded > 1 || s_nativeYieldOff || Lle() || s_halted || s_ucode != UCode::AX ||
        s_mails.empty())
        return 0;
    const uint32_t mail = s_mails.front().value;
    // DSP_YIELD (the frame mixed; the task manager answers "continue" and calls the resume
    // callback), or the Wii microcode's DSP_SYNC (its output written; the task manager calls the
    // request callback). The yield comes while AX waits for the task manager's answer.
    // Also DSP_INIT (DCD10000), once at the task's boot: the task manager marks the task
    // running (DSPTaskInfo state 1) and calls its init callback.
    if (!(mail == 0xDCD10002 && s_axState == AXMail::NextTask) && mail != 0xDCD10004 && mail != 0xDCD10000)
        return 0;
    if (Read32(s_soundTaskAddr + 0x08) & 2)
        return 0;   // (DSPTaskInfo flags: a task being cancelled ends there, the game's handler does that)
    // acknowledged first, as __DSPHandler does: (control & ~(AI|ARAM)) | DSP, writing 1 clears it
    DSP_Write16(0x0A, (uint16_t)((DSP_Read16(0x0A) & ~(CTL_AID | CTL_ARAM)) | CTL_DSP));
    ReadMailHigh();
    ReadMailLow();   // (the mail taken: one behind it raises its own interrupt)
    if (mail == 0xDCD10002)
    {
        s_axState = AXMail::CmdListSize;   // (DSP_MAIL_CONTINUE, 0xCDD10003: the task goes on)
        *callbackOffset = 0x2C;            // (DSPTaskInfo res_cb)
    }
    else if (mail == 0xDCD10000)
    {
        Write32(s_soundTaskAddr + 0x00, 1);   // (DSP_TASK_STATE_RUN)
        *callbackOffset = 0x28;               // (init_cb)
    }
    else
        *callbackOffset = 0x34;            // (req_cb)
    s_nativeYields++;
    return s_soundTaskAddr;
}

// JAudio's frame end and sync mails (DSP_FRAME_END, DSP_SYNC from its "Zelda" microcode,
// dsp_zelda.cpp), answered natively for JAudio's own task manager (osdsp_task.c __DSPHandler,
// Super Mario Sunshine's): with no task but JAudio's own (the game added none with DSPAddTask),
// the frame end is answered DSP_MAIL_CONTINUE (its other bookkeeping, AUDIO_UPDATE_REQUEST and
// the current task, is already as it leaves it then), the sync by the prior task's request
// callback, which the caller runs. Returns the prior task (0: not one of those, nothing done)
// and the callback's offset (0: none).
uint32_t DSP_TakeJAudioMail(uint32_t prior, uint32_t* callbackOffset)
{
    if (!prior || s_tasksAdded > 0 || s_nativeYieldOff || Lle() || s_halted || s_ucode != UCode::ZELDA ||
        s_mails.empty())
        return 0;
    const uint32_t mail = s_mails.front().value;
    if (mail != 0xDCD10004 && mail != 0xDCD10005)
        return 0;
    DSP_Write16(0x0A, (uint16_t)((DSP_Read16(0x0A) & ~(CTL_AID | CTL_ARAM)) | CTL_DSP));   // (its acknowledgement)
    ReadMailHigh();
    ReadMailLow();
    if (mail == 0xDCD10005)
    {
        HandleMail(0xCDD10003);   // (DSP_MAIL_CONTINUE: the microcode runs the commands waiting)
        *callbackOffset = 0;
    }
    else
        *callbackOffset = 0x34;   // (DSPTaskInfo req_cb: JAudio's sync, which reads the voice mail behind)
    s_nativeYields++;
    return prior;
}

static std::atomic<uint64_t> s_nativeMailCalls{ 0 };   // (for the native report: dsp.h)
uint64_t DSP_NativeMailCalls() { return s_nativeMailCalls.load(std::memory_order_relaxed); }
static void CountNative() { s_nativeMailCalls.store(s_nativeMailCalls.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); }

bool DSP_SendMail(uint32_t mail, bool direct, bool axResume, bool skipSync)
{
    CountNative();
    s_direct = direct && !s_directOff;
    s_axResume = axResume;
    s_skipSync = skipSync;
    s_frameDone = false;
    DSP_Write16(0x00, (uint16_t)(mail >> 16));
    DSP_Write16(0x02, (uint16_t)mail);   // (the low half completes it: HandleMail)
    s_direct = false;
    return s_frameDone;
}
uint64_t DSP_DirectFrames() { return s_directFrames; }
bool DSP_MailToDspPending() { CountNative(); return (DSP_Read16(0x00) & 0x8000) != 0; }
bool DSP_MailFromDspPending() { CountNative(); return (DSP_Read16(0x04) & 0x8000) != 0; }
uint32_t DSP_TakeMail()
{
    CountNative();
    const uint32_t hi = DSP_Read16(0x04);
    return hi << 16 | DSP_Read16(0x06);
}

uint16_t DSP_Read16(uint32_t off)
{
    // the DSP at the instruction level owns the mailboxes and its bits of the control register
    if (off <= 0x0A && Lle())
    {
        LleJoin();
        switch (off)
        {
        case 0x00:
            LleMailSlice(false);
            return DSPLLE_ReadMailHigh(true);
        case 0x02: return DSPLLE_ReadMailLow(true);
        case 0x04:
            LleMailSlice(true);
            return DSPLLE_ReadMailHigh(false);
        case 0x06:
            LleWake();   // (its outgoing mailbox is free again: a parked DSP can go on)
            return DSPLLE_ReadMailLow(false);
        case 0x0A: return (uint16_t)((s_control & ~kLleControlMask) | (DSPLLE_ReadControl() & kLleControlMask));
        default: break;
        }
    }
    switch (off)
    {
    case 0x00: return (uint16_t)(s_mboxToDsp >> 16);
    case 0x02: return (uint16_t)s_mboxToDsp;
    case 0x04: return ReadMailHigh();
    case 0x06: return ReadMailLow();
    case 0x0A:
        if ((s_control & CTL_INIT_CODE) && Timebase_Now() >= s_initCodeClearTb) s_control &= ~CTL_INIT_CODE;
        return s_control;
    case 0x12: return s_aramSize;
    case 0x16: return (uint16_t)(s_aramModeReg | 1);   // (bit 0: the ARAM controller is ready)
    case 0x1A: return s_aramRefreshReg;
    case 0x20: return (uint16_t)(s_aramMM >> 16);
    case 0x22: return (uint16_t)s_aramMM;
    case 0x24: return (uint16_t)(s_aramAR >> 16);
    case 0x26: return (uint16_t)s_aramAR;
    case 0x28: return (uint16_t)(s_aramCount >> 16);
    case 0x2A: return (uint16_t)s_aramCount;
    case 0x30: return (uint16_t)(s_aiDmaStart >> 16);
    case 0x32: return (uint16_t)s_aiDmaStart;
    case 0x36: return s_aiDmaCtrl;
    case 0x3A: return AIBlocksLeft();
    default:
        LOG_WARN("DSP: read of unknown register {:#x}", off);
        return 0;
    }
}

void DSP_Write16(uint32_t off, uint16_t v)
{
    // the DSP at the instruction level (Dolphin's HW/DSP.cpp with DSPLLE): the CPU's mailbox goes
    // to it, and the control register's DSP bits (0x0C07) are what it makes of the write; the
    // interrupt bits and masks are the interface's, as below
    if ((off == 0x00 || off == 0x02 || off == 0x0A) && Lle())
    {
        // (the DSP's thread done with its slice first; an interrupt it raised meanwhile is
        // taken after this write, by UpdateInterrupts: taken before, a write acknowledging the
        // DSP's previous interrupt (writing 1 to its bit) would clear the new one with it, and
        // the game would never hear of it. The DSP runs ahead of the CPU, LleKick, so its next
        // interrupt is often raised before the CPU's handler acknowledges the last one)
        LleJoin(false);
        LleWake();   // (the CPU acted: a parked DSP goes on)
        if (off == 0x00) DSPLLE_WriteMailHigh(v);
        else if (off == 0x02) DSPLLE_WriteMailLow(v);
        else
        {
            uint16_t t = (v & ~kLleControlMask) | (DSPLLE_WriteControl(v) & kLleControlMask);
            // (Dolphin: a DSP reset stops the audio DMA too, "kind of a hack")
            if (v & CTL_RESET) s_aiDmaCtrl = 0;
            uint16_t ints = CTL_AID | CTL_ARAM | CTL_DSP;   // (write 1 to clear)
            // pending interrupts stay unless the write has a 1 on them; every other bit is t's
            uint16_t newCtl = (uint16_t)((t & ~ints) | (s_control & ints & ~t));
            newCtl = (newCtl & ~CTL_DMA_STATE) | (s_control & CTL_DMA_STATE);   // (the hardware's)
            s_control = newCtl;
            UpdateInterrupts();
        }
        // (a whole mail written: the DSP answers it at once. Not on a control register write
        // (an interrupt's acknowledgement, the halt or reset bits): run ahead from there too,
        // Call of Duty 2: Big Red One stopped drawing at its front end in about a third of its
        // boot runs (5 of 16); with mails only, 1 of 14. Melee's audio is the same either way)
        if (off == 0x02) LleKick();
        return;
    }
    switch (off)
    {
    case 0x00: s_mboxToDsp = (s_mboxToDsp & 0xFFFF) | ((uint32_t)v << 16); break;
    case 0x02:
        // the low half completes the mail: the microcode gets it, and bit 31 drops (taken)
        s_mboxToDsp = (s_mboxToDsp & 0xFFFF0000) | v;
        HandleMail(s_mboxToDsp);
        s_mboxToDsp &= 0x7FFFFFFF;
        break;
    case 0x0A:
    {
        const uint16_t ints = CTL_AID | CTL_ARAM | CTL_DSP;   // (write 1 to clear)
        if ((s_control ^ v) & CTL_HALT) s_halted = (v & CTL_HALT) != 0;
        // init going from 1 to 0 runs the init microcode, which shows CTL_INIT_CODE for a moment
        const bool initDropped = (s_control & CTL_INIT) && !(v & CTL_INIT);
        // The microcode changes first: SetUCode drops a raised DSP interrupt (CTL_DSP and the
        // PI cause), so the pending bits below are taken from the register after that, and a
        // reset or init write leaves CTL_DSP at 0 whatever its interrupt bits were (B-C4b-2)
        if (v & CTL_RESET) SetUCode(UCode::ROM);
        if (initDropped) SetUCode(UCode::INIT);
        // the written value, less the action bits: a reset restarts the boot ROM, and the CPU's
        // interrupt to the DSP is taken by the stand-in at once (neither reads back)
        uint16_t newCtl = (uint16_t)(v & ~(CTL_RESET | CTL_ASSERT_INT | ints));
        newCtl |= s_control & ints & ~v;
        if (initDropped)
        {
            newCtl |= CTL_INIT_CODE;
            s_initCodeClearTb = Timebase_Now() + 130;
        }
        // the ARAM DMA busy bit is the hardware's, whatever the game writes back
        newCtl = (newCtl & ~CTL_DMA_STATE) | (s_control & CTL_DMA_STATE);
        s_control = newCtl;
        UpdateInterrupts();
        break;
    }
    case 0x12: s_aramSize = v; break;
    case 0x16: s_aramModeReg = v; break;
    case 0x1A: s_aramRefreshReg = v; break;
    case 0x20: s_aramMM = (s_aramMM & 0xFFFF) | ((uint32_t)v << 16); break;
    case 0x22: s_aramMM = (s_aramMM & 0xFFFF0000) | (v & 0xFFE0); break;
    case 0x24: s_aramAR = (s_aramAR & 0xFFFF) | ((uint32_t)v << 16); break;
    case 0x26: s_aramAR = (s_aramAR & 0xFFFF0000) | (v & 0xFFE0); break;
    case 0x28: s_aramCount = (s_aramCount & 0xFFFF) | ((uint32_t)v << 16); break;
    case 0x2A:
        // The count's low half starts the ARAM DMA. 16 MiB of ARAM on a GameCube, which games
        // fill with sound and other data and read back. Bit 31 of the count is the direction:
        // 0 = main memory to ARAM, 1 = ARAM to main memory.
        // Addresses repeat every 64 MiB; past the 16 MiB a console has (no expansion), reads
        // give zeros and writes go nowhere. The SDK's size check (__ARChecksize: test
        // patterns at 0, 2 MiB, 512 B, 16 MiB and 4 MiB, then which ones alias) relies on
        // that and on one more thing real hardware does (Dolphin, verified on hardware):
        // with the size register (0x12) in the check's first mode (4), a write below 4 MiB
        // also lands 4 MiB higher. Then the check finds 16 MiB. (Wrapping at 16 MiB instead
        // made 16 MiB alias 0, and the check found 4 MiB plus a 4 MiB "expansion": 8 MiB.
        // Melee sizes its ARAM heaps for 16 MiB and stops on an assert in lbmemory.c.)
        // The data is copied now, but the transfer finishes (busy bit off, ARINT)
        // only after the time real hardware takes (Dolphin's measurement: 246 CPU cycles per
        // 32 bytes; the time base runs at a 12th of the CPU clock). Games rely on that time:
        // Thousand-Year Door posts an ARQ request and only then adds it to the list its
        // completion callback searches; an instant interrupt ran the callback before that,
        // the request was never marked done, and the game waited for it forever.
        s_aramCount = (s_aramCount & 0xFFFF0000) | (v & 0xFFE0);
        if (g_isGameCube)
        {
            uint8_t* aram = DSP_ARAM();
            uint32_t len = s_aramCount & 0x7FFFFFFF;
            bool toMain = s_aramCount >> 31;
            bool mode4 = (s_aramSize & 0xF) == 4;   // the size check's first mode
            // (main memory's side is the game's address: a range outside RAM moves nothing)
            if (!PhysRangeOk(s_aramMM, len))
            {
                LOG_WARN("DSP: ARAM transfer of {} bytes at {:08x} is outside RAM; dropped", len, s_aramMM);
                len = 0;
            }
            for (uint32_t i = 0; i < len; i++)
            {
                uint32_t ar = (s_aramAR + i) & 0x03FFFFFF;   // repeats every 64 MiB
                uint8_t* m = PhysPtr(s_aramMM + i);
                if (toMain)
                    *m = ar < kAramSize ? aram[ar] : 0;   // past the ARAM: zeros
                else if (ar < kAramSize)                   // past the ARAM: nowhere
                {
                    aram[ar] = *m;
                    if (mode4 && ar < 0x400000) aram[ar + 0x400000] = *m;
                }
            }
            s_aramMM += len;
            s_aramAR += len;
            s_aramCount &= 0x80000000;
            s_control |= CTL_DMA_STATE;
            Sched_Cancel(s_evtAramDma);
            Sched_ScheduleIn(s_evtAramDma, std::max<uint64_t>(1, (uint64_t)(len / 32) * 246 / 12));
            break;
        }
        // A Wii has no ARAM behind the DSP: nothing is copied and the transfer is done at once
        s_control |= CTL_ARAM;
        UpdateInterrupts();
        break;
    case 0x30: s_aiDmaStart = (s_aiDmaStart & 0xFFFF) | ((uint32_t)(v & 0x1FFF) << 16); break;
    case 0x32: s_aiDmaStart = (s_aiDmaStart & 0xFFFF0000) | (v & 0xFFE0); break;
    case 0x36:
    {
        // the audio DMA's control: turning it on latches the address and length; while it runs,
        // new values wait for the end of the buffer playing
        const bool wasOn = (s_aiDmaCtrl & 0x8000) != 0;
        s_aiDmaCtrl = v;
        if (!wasOn && (v & 0x8000))
        {
            AIPushZeros();          // (the zeros of the time it was off end here: AIClockEvent)
            s_aiPushedBlocks = 0;   // (and the buffer counts from here)
            s_aiWaited = 0;         // (AIWaitForGame: a new start owes no wait)
            s_aiCurAddr = s_aiDmaStart;
            constexpr uint32_t blockCountField = 0x7FFF;
            s_aiDmaBlocksLeft = static_cast<uint32_t>(v) & blockCountField;
            if (AIBufferIsLong()) AIClockStart();   // (a long one is sent as it plays)
            // the buffer's play time: 16-bit stereo frames (4 bytes) at the DMA's rate
            const uint32_t len = s_aiDmaBlocksLeft * 32;
            const uint64_t ticks = (uint64_t)len / 4 * TB_FREQ / s_aiSampleRate;
            Sched_Cancel(s_evtAIDma);
            constexpr uint64_t emptyBufferTicks = 1000;
            const uint64_t bufferStart = Timebase_Now();
            const uint64_t playTime = ticks == 0 ? emptyBufferTicks : ticks;
            s_aiBufStartTb = bufferStart;
            s_aiNextTb = bufferStart + playTime;
            Sched_ScheduleAt(s_evtAIDma, s_aiNextTb, 0);   // the buffer's end
            // and the AID interrupt 25 timebase ticks from now. A tick is 12 CPU cycles on both
            // consoles (the timebase counts at a quarter of the bus clock, the CPU runs at three
            // times it), so that is 300 cycles; Dolphin uses 200 (HW/DSP.cpp AUDIO_DMA_CONTROL_LEN:
            // "Sky Crawlers crashes at boot if this is scheduled less than 87 cycles in the
            // future. Other Namco games crash too, see issue 9509. For now we will just push it
            // to 200 cycles"). Ours raised the first one only when the first buffer had played.
            Sched_Cancel(s_evtAidStart);
            Sched_ScheduleAt(s_evtAidStart, s_aiBufStartTb + 25);
        }
        else if (!(v & 0x8000))
        {
            Sched_Cancel(s_evtAIDma);
            Sched_Cancel(s_evtAidStart);
            if (wasOn)
            {
                // Stopped in the middle of a buffer: the blocks the DMA has already read were
                // played, as Dolphin's (UpdateAudioDMA sends each 32-byte block as it reads it);
                // the rest is not (a new start reloads the address and length: Dolphin's
                // AUDIO_DMA_CONTROL_LEN write). Ours hands a buffer over at its end
                // (AIDmaEvent; a long one as it plays: AIClockEvent), so the part played so far
                // and not sent yet goes now. (The Ocarina multi-pack's emulator stops the DMA to
                // start each menu sound, even while one plays.)
                AIPushBlocks(AIBlocksPlayed());
                s_aiPushedBlocks = 0;
                s_aiDmaBlocksLeft = 0;   // (nothing left of it: AIBlocksLeft)
                AIStopped();             // (and zeros from now on, until it starts again: AIClockEvent)
                AIClockStart();
            }
        }
        break;
    }
    default:
        LOG_WARN("DSP: write of {:04x} to unknown register {:#x}", v, off);
        break;
    }
}

// 32-bit accesses are two 16-bit ones, the high half at the lower address
uint32_t DSP_Read32(uint32_t off)
{
    const uint32_t hi = DSP_Read16(off);
    return hi << 16 | DSP_Read16(off + 2);
}

void DSP_Write32(uint32_t off, uint32_t v)
{
    DSP_Write16(off, (uint16_t)(v >> 16));
    DSP_Write16(off + 2, (uint16_t)v);
}

static void AI_InitEvents();

void DSP_Init()
{
    AI_InitEvents();
    s_evtGenDspInterrupt = Sched_RegisterEvent("DSPInt", GenerateDspInterruptEvent);
    s_evtAidStart = Sched_RegisterEvent("AIDStart", AidStartEvent);
    s_evtAIDma = Sched_RegisterEvent("AIStream", AIDmaEvent);
    s_evtAramDma = Sched_RegisterEvent("ARAMDMA", AramDmaEvent);
    s_evtAIClock = Sched_RegisterEvent("AIClock", AIClockEvent);
    AIStopped();   // (the audio DMA is off at power-on: zeros until the game starts it, as Dolphin)
    AIClockStart();
    s_evtLle = Sched_RegisterEvent("DSPLLE", LleEvent, !s_lleEager);   // (scheduled only once it runs: Lle())
    SetUCode(UCode::ROM);   // (its greeting waits in the mailbox)
    s_halted = true;
}

// ------------------------------------------------------------------ AI: the audio streaming interface
// AICR (0x00): bit 0 PSTAT (the streaming sample counter runs), bit 1 AISFR (streaming rate:
// 1 = 48 kHz), bit 2 AIINTMSK, bit 3 AIINT (write 1 to clear), bit 4 AIINTVLD, bit 5 SCRESET
// (write 1: the counter starts again from 0), bit 6 AIDFR (DMA rate: 1 = 32 kHz).
// AIVR (0x04): streaming volume, left in bits 0-7, right in bits 8-15.
// AISCNT (0x08): the streaming sample counter. AIIT (0x0C): the AI interrupt fires when the
// counter reaches it (Dolphin: Core/HW/AudioInterface.cpp, IncreaseSampleCount; games use it
// to follow disc-streamed music, e.g. the SDK's AIRegisterStreamCallback).
static uint32_t s_aiControl = 0;      // AICR as stored (AIINT and SCRESET are actions, not kept)
static uint32_t s_aiVolume = 0;       // AIVR
static uint32_t s_aiCounter = 0;      // AISCNT as of s_aiCounterTb
static uint32_t s_aiIntTiming = 0;    // AIIT
static uint64_t s_aiCounterTb = 0;    // the guest time s_aiCounter was taken at
static bool s_aiInt = false;             // AIINT: the counter reached AIIT
static int s_evtAIInt = -1;

static uint32_t AIStreamRateOf(uint32_t control) { return (control & 2) ? 48000 : 32000; }

// the sample counter moves on at the streaming rate while PSTAT is on
static uint32_t AICounterNow()
{
    if (!(s_aiControl & 1)) return s_aiCounter;
    const uint64_t now = Timebase_Now();
    const uint64_t elapsed = now > s_aiCounterTb ? now - s_aiCounterTb : 0;
    return (uint32_t)(s_aiCounter + elapsed * AIStreamRateOf(s_aiControl) / TB_FREQ);
}

// fix the counter's value as of now, so a change of rate or PSTAT counts from here
static void SnapshotAISampleCounter()
{
    s_aiCounter = AICounterNow();
    s_aiCounterTb = Timebase_Now();
}

static void AIUpdateInterrupt()
{
    PI_SetInterrupt(INT_CAUSE_AI, s_aiInt && (s_aiControl & 4));
}

// the AI interrupt: when the running counter gets to AIIT. Worked out again whenever the
// counter, AIIT or the control register changes. It fires only as the counter moves onto
// AIIT (Dolphin: Core/HW/AudioInterface.cpp, IncreaseSampleCount fires when AIIT is in
// (old, new]): a counter already at AIIT doesn't fire again until it has wrapped. Fired at
// once instead, games whose interrupt handler only acknowledges it (AIIT 0 and the counter
// still at 0 after AIInit: Viewtiful Joe, Tales of Symphonia, Luigi's Mansion) got it again
// as soon as they did, and did nothing else.
static void AIScheduleInt()
{
    Sched_Cancel(s_evtAIInt);
    if (!(s_aiControl & 1)) return;
    uint32_t left = s_aiIntTiming - AICounterNow();
    if (!left) return;   // already there: next time round, about a day of samples away
    uint32_t rate = AIStreamRateOf(s_aiControl);
    // (rounded up: the counter is at AIIT, not a sample short of it, when the event runs)
    uint64_t ticks = ((uint64_t)left * TB_FREQ + rate - 1) / rate;
    Sched_ScheduleIn(s_evtAIInt, ticks + 1);
}

static void AIIntEvent(uint64_t, int64_t)
{
    if (!(s_aiControl & 1)) return;
    s_aiInt = true;
    AIUpdateInterrupt();
}

static void AI_InitEvents() { s_evtAIInt = Sched_RegisterEvent("AIInt", AIIntEvent); }

bool AI_IsPlaying() { return s_aiControl & 1; }
uint32_t AI_StreamRate() { return AIStreamRateOf(s_aiControl); }
uint32_t AI_StreamVolume() { return s_aiVolume; }

uint32_t AI_Read32(uint32_t off)
{
    switch (off)
    {
    case 0x00: return s_aiInt ? (s_aiControl | 8) : s_aiControl;   // (AIINT from the event)
    case 0x04: return s_aiVolume;
    case 0x08:   // sample counter, brought up to now
    {
        const uint32_t sampleCount = AICounterNow();
        return sampleCount;
    }
    case 0x0C:   // interrupt timing (AIIT)
        return s_aiIntTiming;
    default: return 0;
    }
}

void AI_Write32(uint32_t off, uint32_t v)
{
    switch (off)
    {
    case 0x00:
        SnapshotAISampleCounter();   // (at the old rate and PSTAT, up to now)
        s_aiControl = v & ~(8u | 32u);   // (AIINT and SCRESET act, they aren't stored)
        DSP_SetAISampleRate((v & 64) ? 32000 : 48000);   // AIDFR: the audio DMA's rate
        if (v & 32) s_aiCounter = 0;     // SCRESET
        if (v & 8) s_aiInt = false;      // AIINT written as 1: acknowledged
        s_aiCounterTb = Timebase_Now();
        AIScheduleInt();
        AIUpdateInterrupt();
        break;
    case 0x04: s_aiVolume = v; break;
    case 0x08:
        s_aiCounter = v;
        s_aiCounterTb = Timebase_Now();
        AIScheduleInt();
        break;
    case 0x0C:
        SnapshotAISampleCounter();
        s_aiIntTiming = v;
        AIScheduleInt();
        break;
    default: break;
    }
}

// (DSP_DebugState, for a hang report)
static std::string LleDebug()
{
    if (s_lle != 1) return "";
    return std::format(" | lle: {} thread={} job={} parked={} slice={} | {}", DSPLLE_Waiting() ? "waits for the CPU" : "runs",
                       s_lleThreaded, s_lleJob.load(), s_lleParked, s_lleSlice, DSPLLE_DebugLine());
}
