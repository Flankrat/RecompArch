// SPDX-License-Identifier: GPL-2.0-only
// Video Interface: beam timing and display interrupts (DI0-DI3).
#include "hw.h"
#include "../cpu/cpu.h"
#include "../kernel/scheduler.h"
#include "../gecko/gecko.h"
#include "../kernel/memory.h"
#include "../log.h"
#include "../dolphin_flags.h"
#include "../gx/video.h"

static uint16_t s_regs[0x80];   // 0x100 bytes of 16-bit registers
static uint64_t s_t0;           // timebase at half-line 0 of the current timing config
static int s_evt = -1;
uint32_t g_viFieldCount = 0;

static uint16_t& R(uint32_t off) { return s_regs[(off & 0xFF) / 2]; }

static uint32_t EQU() { return R(0x00) & 0xF; }
static uint32_t ACV() { return (R(0x00) >> 4) & 0x3FF; }
static uint32_t PRB_ODD() { return R(0x0E) & 0x3FF; }
static uint32_t PSB_ODD() { return R(0x0C) & 0x3FF; }
static uint32_t PRB_EVEN() { return R(0x12) & 0x3FF; }
static uint32_t PSB_EVEN() { return R(0x10) & 0x3FF; }

static uint32_t HalfLinesOdd() { return 3 * EQU() + PRB_ODD() + 2 * ACV() + PSB_ODD(); }
static uint32_t HalfLinesEven() { return 3 * EQU() + PRB_EVEN() + 2 * ACV() + PSB_EVEN(); }

static uint32_t TotalHalfLines()
{
    // (from the game's timing registers: before it sets them, or with odd values, fewer
    // than 2 would make total / 2 zero, and the schedulers divide by it)
    uint32_t t = HalfLinesOdd() + HalfLinesEven();
    return t >= 2 ? t : 1050;
}

// A half-line lasts HLW video samples. Samples run at 13.5 MHz with the 27 MHz video clock
// and twice as fast with the 54 MHz clock (VICLK, 0x6C bit 0) that progressive (480p) modes
// use, as on the hardware and in Dolphin's VideoInterface. NTSC: HLW 429 -> 1050 half-lines
// = 59.94 fields/s; PAL: HLW 432, 1250 half-lines = 50 fields/s; 480p: 2100 half-lines at
// 54 MHz = 59.94. (This used to guess the frame rate from the half-line count alone,
// 1200 or more meaning PAL, which made 60 Hz progressive modes run at 50 Hz.)
static double TicksPerHalfLine()
{
    uint32_t hlw = R(0x06) & 0x1FF;
    if (hlw == 0) hlw = 429;
    double sampleRate = (R(0x6C) & 1) ? 27000000.0 : 13500000.0;
    return (double)TB_FREQ * hlw / sampleRate;
}

// Logs the field rate when the timing the game set up changes (once per change).
static void LogTiming()
{
    static uint32_t lastTotal = 0, lastHlw = 0, lastClk = 0;
    uint32_t total = TotalHalfLines(), hlw = R(0x06) & 0x1FF, clk = R(0x6C) & 1;
    if (total == lastTotal && hlw == lastHlw && clk == lastClk) return;
    lastTotal = total; lastHlw = hlw; lastClk = clk;
    double fields = 2.0 * (double)TB_FREQ / (TicksPerHalfLine() * total);
    LOG_INFO("VI: {} half-lines per frame, HLW {}, {} MHz clock -> {:.2f} fields/s", total, hlw, clk ? 54 : 27, fields);
}

static uint32_t CurrentHalfLine(uint64_t now)
{
    double hl = (double)(now - s_t0) / TicksPerHalfLine();
    return (uint32_t)((uint64_t)hl % TotalHalfLines());
}

static void UpdateInterrupts()
{
    bool any = false;
    for (int i = 0; i < 4; i++)
    {
        uint16_t hi = R(0x30 + 4 * i);
        if ((hi & 0x8000) && (hi & 0x1000))
            any = true;
    }
    PI_SetInterrupt(INT_CAUSE_VI, any);
}

static uint32_t TargetHalfLine(int i)
{
    uint16_t hi = R(0x30 + 4 * i);
    uint16_t lo = R(0x32 + 4 * i);
    uint32_t vct = hi & 0x7FF;
    uint32_t hct = lo & 0x7FF;
    uint32_t hlw = R(0x06) & 0x1FF;
    if (hlw == 0) hlw = 429;
    if (vct == 0) return ~0u;
    return (vct - 1) * 2 + (hct > hlw ? 1 : 0);
}

// Each field's last active half-line, as Dolphin's VideoInterfaceManager::UpdateParameters
// (the even field moved by the difference of the two PSBs, so both fields are paced alike).
// For the games whose fields are shown at their end (dolphin_flags.h DF_LATE_XFB_OUTPUT:
// Dolphin's EarlyXFBOutput = False): false when the VI shows no active lines.
bool Render_PresentsAtVI();
bool Render_LateXfbOutput();
static bool FieldLastHalfLines(uint32_t& oddLast, uint32_t& evenLast)
{
    const uint32_t equ = 3 * EQU(), acv = 2 * ACV();
    if (!acv) return false;
    const uint32_t oddEnd = equ + PRB_ODD() + acv;
    oddLast = oddEnd - 1;
    const int32_t psbDiff = (int32_t)PSB_ODD() - (int32_t)PSB_EVEN();
    evenLast = (uint32_t)((int32_t)(oddEnd + PSB_ODD() + equ + PRB_EVEN()) - psbDiff) + acv - 1;
    return true;
}
static bool LateOutput() { return Render_PresentsAtVI() && Render_LateXfbOutput(); }

// A display interrupt held back for a moment (OnEvent): its retry is the next event, and a
// VI register write meanwhile mustn't move the event past it (that interrupt would be lost)
static int s_deferred = 0;

static void ScheduleNext()
{
    if (s_evt < 0 || s_deferred) return;
    Sched_Cancel(s_evt);
    uint64_t now = Timebase_Now();
    double tphl = TicksPerHalfLine();
    uint32_t total = TotalHalfLines();
    uint64_t absHl = (uint64_t)((double)(now - s_t0) / tphl);
    uint64_t best = ~0ull;
    for (int i = 0; i < 4; i++)
    {
        if (!(R(0x30 + 4 * i) & 0x1000)) continue;   // masked
        uint32_t t = TargetHalfLine(i);
        if (t >= total) continue;
        uint64_t frameStart = absHl - (absHl % total);
        uint64_t cand = frameStart + t;
        if (cand <= absHl) cand += total;
        if (cand < best) best = cand;
    }
    // also tick once per field so field counters advance even without DIs
    uint64_t nextField = absHl + (total / 2) - (absHl % (total / 2));
    if (nextField < best) best = nextField;
    // and at the end of each field's active lines, for a game whose fields are shown there
    uint32_t oddLast = 0, evenLast = 0;
    if (LateOutput() && FieldLastHalfLines(oddLast, evenLast))
        for (uint32_t t : { oddLast, evenLast })
        {
            if (t >= total) continue;
            uint64_t cand = absHl - (absHl % total) + t;
            if (cand <= absHl) cand += total;
            if (cand < best) best = cand;
        }
    Sched_ScheduleAt(s_evt, s_t0 + (uint64_t)((double)best * tphl) + 1, best);
}

// A frame the CPU wrote into the XFB itself (a movie player decoding into RAM) never comes
// through an EFB copy, so nothing showed it and the hang check saw no frames. When no
// EFB-copy frame has come for 3 frames, the XFB the VI points at is shown from RAM whenever
// its content changes (gx/renderer.cpp Render_PresentRamXFB). Size: width from PICCONF
// (0x48, WPL in 16-pixel units), height the active lines, both fields when interlaced.
void Render_PresentRamXFB(uint32_t addr, uint32_t w, uint32_t h);
extern uint32_t g_framesPresented;
uint32_t VI_GetXFBAddrTop();
static void CheckRamXFB()
{
    static uint32_t lastEfbFrames = 0, ramFrames = 0, stale = 0;
    static uint64_t lastHash = 0;
    uint32_t efbFrames = g_framesPresented - ramFrames;   // frames that came from EFB copies
    bool efbFrame = efbFrames != lastEfbFrames;
    if (efbFrame) { lastEfbFrames = efbFrames; stale = 0; }
    else if (++stale < 3) return;
    uint32_t addr = VI_GetXFBAddrTop();
    uint32_t w = ((R(0x48) >> 8) & 0x7F) * 16;
    // interlaced (DCR NIN clear) usually shows one full frame, its bottom field (BFBL) one
    // line after the top; when both fields point at the same lines there are only ACV of them
    uint32_t bfbb = ((uint32_t)(R(0x24) & 0xFF) << 16) | R(0x26);
    uint32_t bottom = (R(0x24) & 0x1000) ? (bfbb << 5) & 0x1FFFFFFF : bfbb;
    bool fullFrame = !(R(0x02) & 4) && bottom != addr;
    uint32_t h = ACV() * (fullFrame ? 2 : 1);
    if (!addr || !w || !h || addr + w * h * 2 > MEM1_SIZE) return;
    // a cheap look at the content: every 64th word
    const uint32_t* p = (const uint32_t*)PhysPtr(addr);
    uint64_t hash = 1469598103934665603ull;
    for (uint32_t i = 0; i < w * h / 2; i += 64) hash = (hash ^ p[i]) * 1099511628211ull;
    // While EFB copies are coming, what each XFB the VI shows holds in RAM is only where to
    // start from: ours go to the screen, not to RAM, so the hardware would show the copied
    // picture there but our RAM still has whatever was in it before (often zero, which is
    // green in YUV). Only a change after that is a frame the CPU wrote. Call of Duty 2 shows
    // no frames for a moment while it loads before its memory card notice; the XFB it points
    // at, never written in our RAM, flashed up green for one frame. (Per address: games
    // swap between two or three XFBs.)
    static uint32_t copyAddr[4] = {};
    static uint64_t copyHash[4] = {};
    static int copyNext = 0;
    int slot = -1;
    for (int i = 0; i < 4; i++) if (copyAddr[i] == addr) slot = i;
    if (efbFrame)
    {
        if (slot < 0) { slot = copyNext; copyNext = (copyNext + 1) % 4; copyAddr[slot] = addr; }
        copyHash[slot] = hash;
        lastHash = hash;
        return;
    }
    if (hash == lastHash || (slot >= 0 && hash == copyHash[slot])) return;
    // The first look is only where to start from too: before a game's first frame, the XFB
    // the VI points at holds whatever was in RAM (zero here, which is green in YUV), and
    // Super Mario Sunshine turns the picture on a moment before its first EFB copy, so that
    // flashed up green for a frame. A frame the CPU writes changes it after this. And an XFB
    // of zeros is never a picture (black is Y 16, U and V 128): it's RAM nothing wrote.
    bool first = lastHash == 0;
    lastHash = hash;
    if (first) return;
    bool zero = true;
    for (uint32_t i = 0; i < w * h / 2 && zero; i += 64) zero = p[i] == 0;
    if (zero) return;
    if (slot >= 0) copyAddr[slot] = 0;   // the CPU wrote it: from now on it's shown as it changes
    uint32_t before = g_framesPresented;
    Render_PresentRamXFB(addr, w, h);
    ramFrames += g_framesPresented - before;
}

// Frames shown as the VI scans them out (gx/renderer.cpp Render_PresentVIXFB), for the games
// Dolphin runs with "Immediate XFB" off: the XFB the VI shows this field, with Dolphin's sizes
// (VideoInterface.cpp OutputField, with its default "force progressive"): width from PICCONF's
// WPL and line stride from its STD (both in 16-byte units; a line is STD * 32 bytes, two of
// them per field when the XFB holds both fields), the active lines ACV (twice them when both
// fields are in one XFB), the top field's address for the odd field and the bottom's for the
// even one, moved back a line for the field whose PRB is one more.
void Render_PresentVIXFB(uint32_t addr, uint32_t w, uint32_t stride, uint32_t h, uint32_t screen);
bool Render_PresentsAtVI();
static void OutputField(bool odd)
{
    if (!Render_PresentsAtVI()) return;
    uint32_t std = R(0x48) & 0xFF, wpl = (R(0x48) >> 8) & 0x7F;
    bool interlacedXfb = wpl != 0 && std / wpl == 2;
    bool interlacedVideo = (HalfLinesEven() & 1) == 1;
    uint32_t stride = std * 32, w = wpl * 16, h = ACV();
    uint32_t bfbb = ((uint32_t)(R(0x24) & 0xFF) << 16) | R(0x26);
    uint32_t bottom = (R(0x24) & 0x1000) ? (bfbb << 5) & 0x1FFFFFFF : bfbb;
    uint32_t addr = odd ? VI_GetXFBAddrTop() : bottom;
    if (interlacedXfb && interlacedVideo)
    {
        stride /= 2;
        h *= 2;
        if (addr && odd && PRB_ODD() == PRB_EVEN() + 1) addr -= stride;
        if (addr && !odd && PRB_ODD() + 1 == PRB_EVEN()) addr -= stride;
    }
    // The lines a TV shows (480 NTSC, 574 PAL): a game that makes the VI scan fewer, Rogue
    // Squadron II's opening crawl in 304, letterboxes the picture, as the TV shows black
    // above and below them; shown as tall as the screen it was stretched
    uint32_t total = TotalHalfLines();
    uint32_t screen = std::max<uint32_t>(h, total >= 1200 && total < 1300 ? 574 : 480);
    if (addr) Render_PresentVIXFB(addr, w, stride, h, screen);
}

static void OnEvent(uint64_t absHl, int64_t)
{
    uint32_t total = TotalHalfLines();
    uint32_t hl = (uint32_t)(absHl % total);
    // A display interrupt is due: a frame the GP is finishing gets its CP interrupt in first
    // (gx/gx_fifo.cpp GX_CatchUpToBreakpoint says why), and while that one waits for the
    // CPU, this event comes again a moment later (20 us, up to 64 times: 1.3 ms), so the OS
    // handles the CP interrupt before the VI's. Both pending together, the OS takes the VI's
    // first (its priority table), and Need for Speed: Nitro's retrace callback then waited
    // forever for the breakpoint callback.
    bool due = false;
    for (int i = 0; i < 4; i++)
        if (TargetHalfLine(i) == hl && (R(0x30 + 4 * i) & 0x1000)) due = true;
    if (due)
    {
        void GX_CatchUpToBreakpoint();
        if (s_deferred == 0) GX_CatchUpToBreakpoint();
        if ((PI_Read32(0x00) & PI_Read32(0x04) & INT_CAUSE_CP) && s_deferred < 64)
        {
            s_deferred++;
            Sched_ScheduleAt(s_evt, Timebase_Now() + TB_FREQ / 50000, absHl);
            return;
        }
    }
    s_deferred = 0;
    if (hl == 0 || hl == total / 2)
    {
        g_viFieldCount++;
        SI_Poll();   // controllers answer their poll command once a field (hw/si.cpp)
        // RetroAchievements check once a field, as Dolphin's AchievementManager::DoFrame
        // (Core::Callback_NewField, at each field's start in VideoInterface::Update): the
        // sets are written for Dolphin, so their frame counts (hits, deltas) are fields
        { extern void Achievements_OnFrame(); Achievements_OnFrame(); }   // (achievements/achievements.h)
        if (!LateOutput()) OutputField(hl == 0);   // (the odd field starts the frame)
    }
    // or at the end of its active lines, with the VI registers as they are then (Dolphin's
    // EndField with EarlyXFBOutput off, for games that change them while a field scans out:
    // Monsters, Inc. Scream Arena, Prince of Persia: The Sands of Time, Tetris Worlds)
    uint32_t oddLast = 0, evenLast = 0;
    if (LateOutput() && FieldLastHalfLines(oddLast, evenLast) && (hl == oddLast || hl == evenLast))
        OutputField(hl == oddLast);
    if (hl == 0)
    {
        Gecko_RunFrame();   // Gecko codes run once per frame, at its start (runtime/gecko)
        { extern void FifoRec_OnFrame(); FifoRec_OnFrame(); }   // FIFO recordings (gx/fifo_record.h)
        CheckRamXFB();
    }
    for (int i = 0; i < 4; i++)
    {
        if (TargetHalfLine(i) == hl)
            R(0x30 + 4 * i) |= 0x8000;
    }
    UpdateInterrupts();
    ScheduleNext();
}

uint16_t VI_Read16(uint32_t off)
{
    off &= 0xFF;
    switch (off)
    {
    case 0x2C:   // vertical beam position
        return (uint16_t)(1 + CurrentHalfLine(Timebase_Now()) / 2);
    case 0x2E:   // horizontal beam position
    {
        double tphl = TicksPerHalfLine();
        double hl = (double)(Timebase_Now() - s_t0) / tphl;
        double frac = hl - (double)(uint64_t)hl;
        uint32_t hlw = R(0x06) & 0x1FF;
        if (!hlw) hlw = 429;
        uint32_t odd = ((uint64_t)hl) & 1;
        return (uint16_t)(1 + (odd + frac) * hlw);
    }
    case 0x6C:   // VI clock select (27 MHz)
        return R(off);
    case 0x6E:   // VI DTV status: component cable not connected
        return R(off) | 0;
    default:
        return R(off);
    }
}

void VI_Write16(uint32_t off, uint16_t v)
{
    off &= 0xFF;
    switch (off)
    {
    case 0x30: case 0x34: case 0x38: case 0x3C:
        R(off) = v;
        UpdateInterrupts();
        ScheduleNext();
        break;
    case 0x32: case 0x36: case 0x3A: case 0x3E:
        R(off) = v;
        ScheduleNext();
        break;
    case 0x00: case 0x0C: case 0x0E: case 0x10: case 0x12: case 0x06:
    case 0x6C:   // VICLK: 27 or 54 MHz video clock changes the half-line length
        R(off) = v;
        s_t0 = Timebase_Now();
        LogTiming();
        ScheduleNext();
        break;
    case 0x02:
        R(off) = v;
        if (v & 2)   // reset
        {
            for (int i = 0; i < 4; i++) R(0x30 + 4 * i) = 0;
            UpdateInterrupts();
        }
        ScheduleNext();
        break;
    default:
        R(off) = v;
        break;
    }
}

// TFBL: the top field's XFB address (FBB, 24 bits); with POFF (bit 28) set it is stored
// shifted right by 5, as GameCube SDKs do (Dolphin's GetXFBAddressTop)
uint32_t VI_GetXFBAddrTop()
{
    uint32_t fbb = ((uint32_t)(R(0x1C) & 0xFF) << 16) | R(0x1E);
    return (R(0x1C) & 0x1000) ? (fbb << 5) & 0x1FFFFFFF : fbb;
}

void VI_Init()
{
    // State left behind by the system menu (Dolphin's VideoInterface::Preset).
    R(0x00) = 6;                                   // EQU=6, ACV=0
    R(0x02) = 0x0001 | (1 << 8);                   // ENB, FMT=PAL
    R(0x04) = (uint16_t)(105 | (71 << 8));         // HCE, HCS
    R(0x06) = 429;                                 // HLW
    {
        uint32_t htr1 = 64 | (162u << 7) | (373u << 17);
        R(0x08) = (uint16_t)(htr1 >> 16);
        R(0x0A) = (uint16_t)htr1;
    }
    R(0x0C) = 5;   R(0x0E) = 502;                  // odd field PSB/PRB
    R(0x10) = 4;   R(0x12) = 503;                  // even field PSB/PRB
    R(0x30) = 0x1000 | 263; R(0x32) = 430;         // DI0: retrace, enabled
    R(0x34) = 0x1000 | 1;   R(0x36) = 1;           // DI1: enabled
    R(0x6C) = 0;                                   // 27 MHz clock (PAL)
    // component cable plugged (progressive capable), except for games Dolphin runs with
    // progressive scan off because they break with it (ProgressiveScan = False: BMX XXX), as
    // Dolphin's VideoInterface takes it from its progressive scan setting
    R(0x6E) = (g_videoConfig.dolphinFlags & DF_NO_PROGRESSIVE) ? 0 : 1;
    s_t0 = Timebase_Now();
    s_evt = Sched_RegisterEvent("VI", OnEvent);
    ScheduleNext();
}

void VI_SetBootFormat(bool pal)
{
    // The format the system menu left the VI in is the console's (its region's), and the
    // SDK's VIInit keeps it when it reads 0x800000CC: a USA console left in PAL timings made
    // Brawl (NTSC) run at 50 fields per second.
    R(0x02) = (uint16_t)((R(0x02) & ~(3u << 8)) | ((pal ? 1u : 0u) << 8));
}
