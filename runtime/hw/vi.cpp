// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// The video interface: beam timing, display interrupts and the field events that drive frame
// output, controller polls and per-frame work.
// The register semantics (presets, write side effects, interrupt matching, beam position, the
// field half-line counts, the sample clock and the XFB address) are ported from Dolphin's
// Core/HW/VideoInterface.cpp (GPL-2.0-or-later). Modified for RecompArch: switch-style
// VI_Read16/VI_Write16 entry points instead of MMIO tables; the beam is worked out from guest
// time since a time origin instead of being stepped half-line by half-line, with one scheduler
// event on the half-lines where something happens; a timing register write restarts the count
// at half-line 0; the clock select starts at 27 MHz;
// the DTV NTSC-J bit stays 0.
#include "hw.h"
#include "../cpu/cpu.h"
#include "../kernel/scheduler.h"
#include "../gecko/gecko.h"
#include "../kernel/memory.h"
#include "../log.h"
#include "../dolphin_flags.h"
#include "../gx/video.h"

#include <algorithm>
#include <cstdint>

static uint16_t s_viRegBlock[0x80];   // the block's 0x100 bytes as 16-bit registers
static uint64_t s_t0 = 0;       // the guest time of half-line 0 under the current timing
static int s_evt = -1;
uint32_t g_viFieldCount = 0;    // fields shown so far

// the 16-bit register at a byte offset
static uint16_t& R(uint32_t off) { return s_viRegBlock[(off & 0xFF) / 2]; }

// Vertical timing (0x00) and the odd/even field blanking (0x0C/0x0E, 0x10/0x12)
static uint32_t EQU() { return R(0x00) & 0xF; }
static uint32_t ACV() { return (R(0x00) >> 4) & 0x3FF; }
static uint32_t PRB_ODD() { return R(0x0E) & 0x3FF; }
static uint32_t PSB_ODD() { return R(0x0C) & 0x3FF; }
static uint32_t PRB_EVEN() { return R(0x12) & 0x3FF; }
static uint32_t PSB_EVEN() { return R(0x10) & 0x3FF; }
static uint32_t OddFieldLength() { return 3 * EQU() + PRB_ODD() + 2 * ACV() + PSB_ODD(); }
static uint32_t HalfLinesEven() { return 3 * EQU() + PRB_EVEN() + 2 * ACV() + PSB_EVEN(); }

// half-lines in a whole frame (both fields)
static uint32_t TotalHalfLines()
{
    // (from the game's timing registers: before it sets them, or with odd values, fewer
    // than 2 would make total / 2 zero, and the schedulers divide by it)
    const uint32_t t = OddFieldLength() + HalfLinesEven();
    return t >= 2 ? t : 1050;
}

// The half-line of the frame where the even field starts: right after the odd field's own
// half-lines (Dolphin's VideoInterfaceManager::Update). The same as half the frame when the
// two fields are equal, as in every standard timing; with an odd total the fields differ by
// one half-line. Half the frame is used in three cases: the fallback frame of TotalHalfLines,
// an empty odd field, and an empty even field (the odd field's count equal to the whole frame).
static uint32_t EvenFieldStart()
{
    const uint32_t odd = OddFieldLength(), total = TotalHalfLines();
    return odd > 0 && odd < total ? odd : total / 2;
}

// A half-line lasts HLW video samples. Samples run at 13.5 MHz with the 27 MHz video clock
// and twice as fast with the 54 MHz clock (VICLK, 0x6C bit 0) that progressive (480p) modes
// use, as on the hardware and in Dolphin's VideoInterface. NTSC: HLW 429 -> 1050 half-lines
// = 59.94 fields/s; PAL: HLW 432, 1250 half-lines = 50 fields/s; 480p: 2100 half-lines at
// 54 MHz = 59.94. (This used to guess the frame rate from the half-line count alone,
// 1200 or more meaning PAL, which made 60 Hz progressive modes run at 50 Hz.)
// HLW, the half-line's width in samples (register 0x06 bits 0-8); unset reads as NTSC's 429
static uint32_t HalfLineWidth()
{
    constexpr uint32_t defaultHalfLineWidth = 429;
    const uint32_t widthField = R(0x06) & 0x1FFu;   // half-line width in video samples
    return widthField != 0 ? widthField : defaultHalfLineWidth;
}

static double TicksPerHalfLine()
{
    const double halfLineWidth = static_cast<double>(HalfLineWidth());
    const double sampleRate = (R(0x6C) & 1u) != 0 ? 27.0e6 : 13.5e6;   // samples per second
    return static_cast<double>(TB_FREQ) * halfLineWidth / sampleRate;
}

// Logs the field rate when the timing the game set up changes (once per change).
static void LogTiming()
{
    static uint32_t lastTotal = 0, lastHlw = 0, lastClk = 0;
    uint32_t total = TotalHalfLines(), hlw = R(0x06) & 0x1FF, clk = R(0x6C) & 1;
    if (total == lastTotal && hlw == lastHlw && clk == lastClk) return;
    lastTotal = total; lastHlw = hlw; lastClk = clk;
    double fields = 2.0 * (double)TB_FREQ / (TicksPerHalfLine() * total);
    LOG_INFO("VI: {} half-lines a frame, half-line width {}, {} MHz clock: {:.2f} fields a second",
             total, hlw, clk ? 54 : 27, fields);
}

// the half-line within the frame at a guest time
static uint32_t HalfLineAt(uint64_t tb)
{
    const uint64_t elapsed = tb > s_t0 ? tb - s_t0 : 0;
    return (uint32_t)((uint64_t)(elapsed / TicksPerHalfLine()) % TotalHalfLines());
}

// the VI's interrupt line: any display interrupt with both its status and enable bits set
static void UpdateInterrupts()
{
    bool any = false;
    for (int i = 0; i < 4; i++)
        if ((R(0x30 + 4 * i) & 0x9000) == 0x9000) any = true;
    PI_SetInterrupt(INT_CAUSE_VI, any);
}

// The half-line display interrupt i fires on: line VCT's first half, or its second when HCT
// lies past the half-line width. VCT 0 never matches (all ones).
static uint32_t TargetHalfLine(int interruptIndex)
{
    constexpr uint32_t neverMatches = 0xFFFFFFFFu;
    const uint32_t registerOffset = 4u * static_cast<uint32_t>(interruptIndex);
    const uint32_t verticalCount = R(0x30 + registerOffset) & 0x7FFu;
    const uint32_t horizontalCount = R(0x32 + registerOffset) & 0x7FFu;
    if (verticalCount == 0) return neverMatches;
    const uint32_t secondHalf = horizontalCount > HalfLineWidth() ? 1u : 0u;
    return (verticalCount - 1) * 2 + secondHalf;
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

// The field event goes on the next half-line where something happens: an enabled display
// interrupt's half-line, a field's start, or (with late output) a field's last active half-line
static void ScheduleNext()
{
    if (s_evt < 0 || s_deferred) return;   // (a held-back interrupt's retry is the next event)
    Sched_Cancel(s_evt);
    const double ticksPerHalfLineNow = TicksPerHalfLine();
    const uint64_t now = Timebase_Now();
    const uint64_t absNow = now > s_t0 ? (uint64_t)((now - s_t0) / ticksPerHalfLineNow) : 0;
    const uint32_t total = TotalHalfLines();
    const uint64_t frameBaseHalfLine = absNow - absNow % total;
    uint64_t best = ~0ull;
    // a half-line of the frame, in this frame or the next, whichever comes first after now
    auto consider = [&](uint64_t inFrame) {
        for (uint64_t base : { frameBaseHalfLine, frameBaseHalfLine + total })
            if (base + inFrame > absNow && base + inFrame < best) best = base + inFrame;
    };
    for (int i = 0; i < 4; i++)
    {
        const uint32_t target = TargetHalfLine(i);
        if ((R(0x30 + 4 * i) & 0x1000) && target < total) consider(target);
    }
    // the two field starts (the frame's start and the even field's)
    consider(0);
    consider(EvenFieldStart());
    uint32_t oddLast = 0, evenLast = 0;
    if (LateOutput() && FieldLastHalfLines(oddLast, evenLast))
    {
        if (oddLast < total) consider(oddLast);
        if (evenLast < total) consider(evenLast);
    }
    Sched_ScheduleAt(s_evt, s_t0 + (uint64_t)(best * ticksPerHalfLineNow) + 1, best);
}

// A frame the CPU wrote into the XFB itself (a movie player decoding into RAM) never comes
// through an EFB copy, so nothing showed it and the hang check saw no frames. When no
// EFB-copy frame has come for 3 frames, the XFB the VI points at is shown from RAM whenever
// its content changes (gx/renderer.cpp Render_PresentRamXFB). Size: width from PICCONF
// (0x48, WPL in 16-pixel units), height the active lines, both fields when interlaced.
void Render_PresentRamXFB(uint32_t addr, uint32_t w, uint32_t h);
extern uint32_t g_framesPresented;
uint32_t VI_GetXFBAddrTop();
uint32_t VI_GetXFBAddrBottom();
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
    uint32_t bottom = VI_GetXFBAddrBottom();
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
    uint32_t bottom = VI_GetXFBAddrBottom();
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
    const uint32_t total = TotalHalfLines();
    uint32_t screen = std::max<uint32_t>(h, total >= 1200 && total < 1300 ? 574 : 480);
    if (addr) Render_PresentVIXFB(addr, w, stride, h, screen);
}

// The field event, on the half-line ScheduleNext chose (userdata: its count since s_t0)
static void OnEvent(uint64_t absHl, int64_t)
{
    const uint32_t total = TotalHalfLines();
    const uint32_t hl = (uint32_t)(absHl % total);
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
    // a field starts: the odd one at half-line 0, the even one after the odd field's half-lines
    if (hl == 0 || hl == EvenFieldStart())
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
    // display interrupts on this half-line: the status is set whether or not it is enabled
    for (int i = 0; i < 4; i++)
        if (TargetHalfLine(i) == hl) R(0x30 + 4 * i) |= 0x8000;
    UpdateInterrupts();
    ScheduleNext();
}

uint16_t VI_Read16(uint32_t off)
{
    off &= 0xFF;
    switch (off)
    {
    case 0x2C:   // vertical beam position: the line (1-based) of the current half-line
        return (uint16_t)(1 + HalfLineAt(Timebase_Now()) / 2);
    case 0x2E:   // horizontal beam position: samples into the current line
    {
        // (the half-line's parity counts within the frame, as Dolphin's count does: it
        // restarts at 0 with each frame, so with an odd total the frame's last half-line and
        // its first are both a line's first half)
        const uint64_t now = Timebase_Now();
        const double pos = now > s_t0 ? (now - s_t0) / TicksPerHalfLine() : 0.0;
        const uint64_t abs = (uint64_t)pos;
        const uint32_t hl = (uint32_t)(abs % TotalHalfLines());
        const uint32_t hlw = HalfLineWidth();   // samples per half-line
        const uint32_t v = 1 + (uint32_t)(((hl & 1) + (pos - (double)abs)) * hlw);
        return (uint16_t)std::clamp<uint32_t>(v, 1, 2 * hlw);
    }
    default: return R(off);
    }
}

void VI_Write16(uint32_t off, uint16_t v)
{
    off &= 0xFF;
    switch (off)
    {
    case 0x30: case 0x34: case 0x38: case 0x3C:   // display interrupt: VCT, enable, status
        R(off) = v;
        UpdateInterrupts();
        ScheduleNext();
        break;
    case 0x32: case 0x36: case 0x3A: case 0x3E:   // display interrupt: HCT
        R(off) = v;
        ScheduleNext();
        break;
    case 0x00: case 0x06: case 0x0C: case 0x0E: case 0x10: case 0x12: case 0x6C:
        // the frame's timing changed: the beam starts again at half-line 0 from now
        R(off) = v;
        s_t0 = Timebase_Now();
        LogTiming();
        ScheduleNext();
        break;
    case 0x02:
    {
        // display control: ENB, NIN, DLR, LE0, LE1 and FMT are stored; the reset bit is an action
        // that clears every display interrupt register
        R(0x02) = (uint16_t)((R(0x02) & ~0x03FFu) | (v & 0x03FDu));
        if (v & 2)
        {
            for (uint32_t o = 0x30; o < 0x40; o += 2) R(o) = 0;
            UpdateInterrupts();
        }
        ScheduleNext();
        break;
    }
    case 0x1C: case 0x20: case 0x24: case 0x28:
        // an XFB address's high word: any of bits 13-15 written clears POFF
        R(off) = v;
        if (v & 0xE000) R(off) &= ~0x1000;
        break;
    case 0x2C: case 0x2E:
        LOG_DEBUG("VI: write of {:04x} to the beam position {:#x} ignored", v, off);
        break;
    default: R(off) = v; break;
    }
}

// TFBL: the top field's XFB address (FBB, 24 bits); with POFF (bit 28) set it is stored
// shifted right by 5, as GameCube SDKs do (Dolphin's GetXFBAddressTop)
uint32_t VI_GetXFBAddrTop()
{
    uint32_t fbb = ((uint32_t)(R(0x1C) & 0xFF) << 16) | R(0x1E);
    return (R(0x1C) & 0x1000) ? (fbb << 5) & 0x1FFFFFFF : fbb;
}

// BFBL: the bottom field's XFB address. The top field's POFF says how this one is stored too
// (Dolphin's GetXFBAddressBottom). Brawl and Metroid Prime Trilogy set POFF in TFBL only: with
// BFBL's own bit Brawl's 10000800 read as 00800040, and every second field had no picture.
uint32_t VI_GetXFBAddrBottom()
{
    uint32_t fbb = ((uint32_t)(R(0x24) & 0xFF) << 16) | R(0x26);
    return (R(0x1C) & 0x1000) ? (fbb << 5) & 0x1FFFFFFF : fbb;
}

// a 32-bit register as its two 16-bit halves, high word first
static void Set32(uint32_t off, uint32_t v)
{
    R(off) = (uint16_t)(v >> 16);
    R(off + 2) = (uint16_t)v;
}

void VI_Init()
{
    // the state the VI is in before the game sets its own mode
    for (uint16_t& r : s_viRegBlock) r = 0;
    constexpr uint16_t equalisation = 6, activeVideoLines = 0;
    R(0x00) = static_cast<uint16_t>((activeVideoLines << 4) | equalisation);   // EQU 6, ACV 0
    R(0x02) = (1u << 8) | 1u;                   // ENB = 1, FMT = 1 [VI_SetBootFormat]
    Set32(0x04, (71u << 24) | (105u << 16) | 429u);              // HCS = 71, HCE = 105, HLW = 429
    Set32(0x08, (373u << 17) | (162u << 7) | 64u);               // HBS640 = 373, HBE640 = 162, HSY = 64
    Set32(0x0C, (5u << 16) | 502u);                              // odd: PSB = 5, PRB = 502
    Set32(0x10, (4u << 16) | 503u);                              // even: PSB = 4, PRB = 503
    Set32(0x14, (520u << 21) | (12u << 16) | (520u << 5) | 12u); // burst blanking, odd
    Set32(0x18, (519u << 21) | (13u << 16) | (519u << 5) | 13u); // burst blanking, even
    Set32(0x30, (1u << 28) | (263u << 16) | 430u);               // DI0: ENB = 1, VCT = 263, HCT = 430
    Set32(0x34, (1u << 28) | (1u << 16) | 1u);                   // DI1: ENB = 1, VCT = 1, HCT = 1
    R(0x48) = (40u << 8) | 40u;                 // picture configuration: WPL 40, STD 40
    R(0x6C) = 0;                                // 27 MHz clock on every disc
    // component cable plugged (progressive scan offered), unless the game is known to break
    R(0x6E) = (g_videoConfig.dolphinFlags & DF_NO_PROGRESSIVE) ? 0 : 1;
    const uint64_t fieldOrigin = Timebase_Now();
    s_t0 = fieldOrigin;   // half-line 0 is now
    const int fieldEvent = Sched_RegisterEvent("VI", OnEvent, false);
    s_evt = fieldEvent;
    LogTiming();
    ScheduleNext();
}

void VI_SetBootFormat(bool pal)
{
    // The format the system menu left the VI in is the console's (its region's), and the
    // SDK's VIInit keeps it when it reads 0x800000CC: a USA console left in PAL timings made
    // Brawl (NTSC) run at 50 fields per second.
    R(0x02) = (uint16_t)((R(0x02) & ~(3u << 8)) | ((pal ? 1u : 0u) << 8));
}
