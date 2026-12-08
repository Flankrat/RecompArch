// SPDX-License-Identifier: GPL-2.0-only
// High-level replacement for the WPAD library (Wii Remote over Bluetooth).
//
// The Bluetooth stack is never started. Instead the WPAD API functions that KPAD
// and the game use are replaced: for each player set to a Wii Remote, a Wii Remote +
// Nunchuk is reported with samples synthesised from the PC controller (motion.cpp), or
// taken from a real Wii Remote the engine drives itself (wiimote_real.cpp).
#include "../config.h"
#include "../audio/audio_out.h"
#include "gamepad.h"
#include "motion.h"
#include "wiimote_real.h"
#include "../kernel/memory.h"
#include "../cpu/cpu.h"
#include "../log.h"
#include "../game_addrs.h"
#include "../platform/input.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>

namespace
{
enum : int32_t
{
    WPAD_ERR_NONE = 0,
    WPAD_ERR_NO_CONTROLLER = -1,
    WPAD_ERR_BUSY = -2,
};
enum : uint32_t
{
    WPAD_DEV_CORE = 0,
    WPAD_DEV_FREESTYLE = 1,
    WPAD_DEV_CLASSIC = 2,
    WPAD_DEV_NOT_FOUND = 253,
};

struct Chan
{
    uint32_t samplingCb = 0;
    uint32_t connectCb = 0;
    uint32_t extensionCb = 0;
    bool reported = false;      // connection state last reported to the game
    uint32_t reportedExt = 0;   // extension last reported to the game (WPAD_DEV_CORE: none)
    uint32_t dataFormat = 5;   // WPAD_FMT_FREESTYLE_ACC_DPD
    bool motor = false;
    bool dpd = false;           // the pointer camera (WPADControlDpd); off until a game turns it on, as on a console
    bool speaker = false;       // WPADControlSpeaker ON .. OFF
    int32_t adpcmPred = 0, adpcmStep = 127;
    uint64_t lastSampleTb = 0;
    bool dropped = false;       // disconnected by the game (WPADDisconnect) until a button is pressed
};

Chan s_chan[4];
bool s_wpadInit = false;

// An older SDK's sample ring (WPADSetAutoSamplingBuf): WPAD writes each new sample into the
// next entry of the game's buffer, its KPAD asks for the newest one (WPADGetLatestIndexInBuf)
// and reads back from there. Twilight Princess reads its remotes this way only.
struct AutoBuf
{
    uint32_t buf = 0, count = 0;   // the game's ring and its number of entries (0: none)
    int32_t latest = -1;           // the newest entry written
    uint64_t lastTb = 0;           // the time of the newest sample (200 a second, as a real remote)
};
AutoBuf s_auto[4];

struct PendingCb
{
    uint32_t func;
    uint32_t r3, r4;
    int speakerChan = -1;   // speaker command: channel whose state changes on completion
    int speakerOn = -1;     // 1: speaker becomes enabled, 0: disabled
};
std::deque<PendingCb> s_pending;

// Remote 1 is always present (keyboard works without a pad); 2-4 follow the controllers.
// Like real remotes, 2-4 stay off after the game disconnects them (it does so for the
// extra remotes in single-player menus) until a button on that controller is pressed.
bool Connected(int chan)
{
    if (chan < 0 || chan >= 4) return false;
    PadType type = Gamepad_Type(chan);
    // a real remote is there while it answers (input/wiimote_real.cpp)
    if (type == PadType::RealWiiRemote) return WiimoteReal_IsConnected(chan);
    // a controller set to be a GameCube controller is not also a Wii Remote
    if (type != PadType::WiiRemote || !Gamepad_IsConnected(chan)) return false;
    Chan& ch = s_chan[chan];
    if (ch.dropped)
    {
        GamepadState pad;
        Gamepad_Poll(chan, pad);
        if (!pad.buttons) return false;
        ch.dropped = false;
    }
    return true;
}

void CallGuest(PPCContext& ctx, uint8_t* base, uint32_t func, uint32_t r3, uint32_t r4)
{
    PPCContext saved = ctx;
    ctx.r[1] -= 0x100;
    ctx.r[3] = r3;
    ctx.r[4] = r4;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, func);   // may live in the interpreted HOME menu module
    ctx = saved;
}

// What is plugged into a (connected) remote: the emulated one has a Nunchuk unless the game
// is played with the remote alone held sideways; a real one has what the player plugged in
// (only the Nunchuk is passed on so far).
uint32_t DeviceType(int chan)
{
    if (Gamepad_Type(chan) == PadType::RealWiiRemote)
    {
        RealExt e = WiimoteReal_Extension(chan);
        return e == RealExt::Nunchuk ? WPAD_DEV_FREESTYLE : e == RealExt::Classic ? WPAD_DEV_CLASSIC : WPAD_DEV_CORE;
    }
    return Motion_DeviceType(chan);
}
}   // namespace

namespace
{
// Calls the game's connection and extension callbacks for remotes that came or went.
void PumpConnections(PPCContext& ctx, uint8_t* base)
{
    for (int c = 0; c < 4; c++)
    {
        Chan& ch = s_chan[c];
        bool conn = Connected(c);
        if (ch.connectCb && conn != ch.reported)
        {
            ch.reported = conn;
            LOG_INFO("WPAD: controller {} {}", c, conn ? "connected" : "disconnected");
            if (!conn) ch.reportedExt = WPAD_DEV_CORE;
            CallGuest(ctx, base, ch.connectCb, c, conn ? (uint32_t)WPAD_ERR_NONE : (uint32_t)WPAD_ERR_NO_CONTROLLER);
        }
        // extension plugged in or pulled out (the emulated remote always has a Nunchuk)
        uint32_t ext = conn ? DeviceType(c) : (uint32_t)WPAD_DEV_CORE;
        if (conn && ch.extensionCb && ext != ch.reportedExt)
        {
            ch.reportedExt = ext;
            LOG_INFO("WPAD: controller {}: {}", c,
                     ext == WPAD_DEV_FREESTYLE ? "Nunchuk attached" : ext == WPAD_DEV_CLASSIC ? "Classic Controller attached" : "no extension");
            CallGuest(ctx, base, ch.extensionCb, c, ext);
        }
    }
}
}   // namespace

// The callbacks of finished requests, in order
static void RunPending(PPCContext& ctx, uint8_t* base)
{
    while (!s_pending.empty())
    {
        PendingCb p = s_pending.front();
        s_pending.pop_front();
        if (p.speakerChan >= 0 && p.speakerOn >= 0) s_chan[p.speakerChan].speaker = p.speakerOn != 0;
        if (p.func) CallGuest(ctx, base, p.func, p.r3, p.r4);
    }
}

// The connection callbacks at an interrupt point (ppc_check_irq, interrupts enabled), about
// every 10 ms. A real remote's connection reaches the game from the Bluetooth stack's own
// alarm, whether or not the game reads KPAD. WPAD_Pump only runs when the game reads KPAD,
// and Metroid Prime 3 doesn't until its connect callback has said a remote is there (it
// showed "Communications with the Wii Remote have been interrupted" forever). The callback
// runs with interrupts off, as the stack's handler does, and never inside another one.
void WPAD_PollConnections(PPCContext& ctx, uint8_t* base)
{
    static uint64_t next = 0;
    static bool busy = false;
    if (!s_wpadInit || busy) return;
    uint64_t now = Timebase_Now();
    if (now < next) return;
    next = now + TB_FREQ / 100;
    if (s_pending.empty() &&
        !std::any_of(std::begin(s_chan), std::end(s_chan), [](const Chan& ch) { return ch.connectCb || ch.extensionCb; }))
        return;
    busy = true;
    uint32_t msr = ctx.msr;
    ctx.msr &= ~0x8000u;   // MSR[EE]
    PumpConnections(ctx, base);
    // and the callbacks of finished requests (WPADControlDpd, WPADGetInfoAsync, ...): a real
    // remote's answer reaches them from the Bluetooth stack too, read or not. Twilight
    // Princess's older KPAD waits for its WPADControlDpd callback before it reads any sample,
    // and it has no KPADReadCore, the only other place they ran (WPAD_Pump).
    RunPending(ctx, base);
    ctx.msr = msr;
    busy = false;
}

// Runs pending connection callbacks and feeds samples to KPAD's sampling callback.
void WPAD_CheckRumble();
void WPAD_Pump(PPCContext& ctx, uint8_t* base)
{
    WPAD_CheckRumble();
    PumpConnections(ctx, base);
    RunPending(ctx, base);
    // Real Wii Remotes report at ~200 Hz; deliver the samples that are due.
    uint64_t now = Timebase_Now();
    uint64_t period = TB_FREQ / 200;
    for (int c = 0; c < 4; c++)
    {
        Chan& ch = s_chan[c];
        if (!ch.samplingCb || !Connected(c)) continue;
        static bool fed[4] = {};
        if (!fed[c]) { fed[c] = true; LOG_INFO("WPAD: feeding samples to channel {}", c); }
        if (ch.lastSampleTb == 0 || now - ch.lastSampleTb > period * 16) ch.lastSampleTb = now - period;
        int n = 0;
        while (ch.lastSampleTb + period <= now && n < 16)
        {
            ch.lastSampleTb += period;
            if (Gamepad_Type(c) != PadType::RealWiiRemote) Motion_Step(c, 1.0f / 200.0f);   // emulated motion
            CallGuest(ctx, base, ch.samplingCb, c, 0);
            n++;
        }
    }
}

// One sample's size in the ring for a data format (as the SDK's WPADSetAutoSamplingBuf works it
// out, Twilight Princess 8036914C): the remote alone, with a Nunchuk, with a Classic Controller,
// or the bigger "full" format
static uint32_t SampleSize(uint32_t fmt)
{
    return fmt <= 2 ? 0x2A : fmt <= 5 ? 0x32 : fmt <= 8 ? 0x5A : 0x36;
}

// Writes the samples due since the last one into a channel's ring (WPADGetLatestIndexInBuf asks)
static void FillAutoBuf(int c)
{
    AutoBuf& a = s_auto[c];
    if (!a.buf || !a.count) return;
    uint64_t now = Timebase_Now();
    uint64_t period = TB_FREQ / 200;
    if (a.lastTb == 0 || now - a.lastTb > period * 16) a.lastTb = now - period;
    uint32_t size = SampleSize(s_chan[c].dataFormat);
    for (int n = 0; a.lastTb + period <= now && n < 16; n++)
    {
        a.lastTb += period;
        int32_t idx = (a.latest + 1) % (int32_t)a.count;
        uint32_t st = a.buf + (uint32_t)idx * size;
        // the status writers fill up to 0x36 bytes: what lies past this entry (the start of the
        // next, older one, which the game may still read) is put back afterwards
        uint8_t keep[0x36];
        uint32_t extra = size < 0x36 ? 0x36 - size : 0;
        if (extra) memcpy(keep, GuestPtr(st + size), extra);
        if (Gamepad_Type(c) == PadType::RealWiiRemote)
            WiimoteReal_FillStatus(c, st, Motion_GravityUnit(0));
        else
        {
            Motion_Step(c, 1.0f / 200.0f);   // emulated motion
            Motion_FillStatus(c, st, Connected(c));
        }
        if (extra) memcpy(GuestPtr(st + size), keep, extra);
        a.latest = idx;
    }
}

// void WPADSetAutoSamplingBuf(s32 chan, void* buf, u32 count)
PPC_OVERRIDE(WPADSetAutoSamplingBuf)
{
    int c = (int)ctx.r[3] & 3;
    s_auto[c] = AutoBuf{};
    s_auto[c].buf = ctx.r[4];
    s_auto[c].count = ctx.r[4] ? ctx.r[5] : 0;
    LOG_INFO("WPAD: channel {} samples into a ring of {} at {:08x}", c, s_auto[c].count, ctx.r[4]);
}

// s32 WPADGetLatestIndexInBuf(s32 chan): the samples due are written first
PPC_OVERRIDE(WPADGetLatestIndexInBuf)
{
    int c = (int)ctx.r[3] & 3;
    static bool logged = false;
    if (!logged) { logged = true; LOG_INFO("WPAD: the game reads its sample ring (channel {})", c); }
    FillAutoBuf(c);
    ctx.r[3] = (uint32_t)std::max(s_auto[c].latest, 0);
}

// Another program took main.dol's place (cpu.cpp; e.g. Wii Sports + Wii Sports Resort's menu
// starting the game picked): on a console it boots afresh, its WPAD library with no callbacks.
// The HLE keeps the callbacks outside the game's memory, so they are dropped here: else the new
// program's WPADSetConnectCallback got the old program's callback back as "the previous one",
// and its KPAD called it (an address in the old program's code: Wii Sports crashed at start).
void WPAD_ProgramSwitched()
{
    for (Chan& c : s_chan) c = Chan{};
    for (AutoBuf& a : s_auto) a = AutoBuf{};
    s_pending.clear();
    s_wpadInit = false;
}

// ------------------------------------------------------------------ overrides
// WPADInit
PPC_OVERRIDE(WPADInit)
{
    s_wpadInit = true;
    LOG_INFO("WPAD: init (Bluetooth stack replaced by HLE)");
}

// WPADGetStatus -> WPAD_STATE_SETUP
PPC_OVERRIDE(WPADGetStatus)
{
    ctx.r[3] = 3;
}

// s32 WPADProbe(s32 chan, u32* type)
PPC_OVERRIDE(WPADProbe)
{
    int chan = (int)ctx.r[3];
    uint32_t typePtr = ctx.r[4];
    if (chan < 0 || chan > 3 || !Connected(chan))
    {
        if (typePtr) Write32(typePtr, WPAD_DEV_NOT_FOUND);
        ctx.r[3] = (uint32_t)WPAD_ERR_NO_CONTROLLER;
        return;
    }
    if (typePtr) Write32(typePtr, DeviceType(chan));
    ctx.r[3] = WPAD_ERR_NONE;
}

// WPADSamplingCallback WPADSetSamplingCallback(s32 chan, WPADSamplingCallback cb)
PPC_OVERRIDE(WPADSetSamplingCallback)
{
    int chan = (int)ctx.r[3] & 3;
    uint32_t old = s_chan[chan].samplingCb;
    s_chan[chan].samplingCb = ctx.r[4];
    if (ctx.r[4] && !old) LOG_INFO("WPAD: channel {} sampling callback {:08x}", chan, ctx.r[4]);
    ctx.r[3] = old;
}

// WPADConnectCallback WPADSetConnectCallback(s32 chan, WPADConnectCallback cb)
PPC_OVERRIDE(WPADSetConnectCallback)
{
    int chan = (int)ctx.r[3] & 3;
    uint32_t old = s_chan[chan].connectCb;
    s_chan[chan].connectCb = ctx.r[4];
    s_chan[chan].reported = false;
    if (ctx.r[4] && !old) LOG_INFO("WPAD: channel {} connect callback {:08x}", chan, ctx.r[4]);
    ctx.r[3] = old;
}

// WPADExtensionCallback WPADSetExtensionCallback(s32 chan, WPADExtensionCallback cb)
PPC_OVERRIDE(WPADSetExtensionCallback)
{
    int chan = (int)ctx.r[3] & 3;
    uint32_t old = s_chan[chan].extensionCb;
    s_chan[chan].extensionCb = ctx.r[4];
    s_chan[chan].reportedExt = WPAD_DEV_CORE;   // report the extension again
    ctx.r[3] = old;
}

// void WPADRead(s32 chan, void* status)
PPC_OVERRIDE(WPADRead)
{
    int chan = (int)ctx.r[3];
    uint32_t st = ctx.r[4];
    if (chan < 0 || chan > 3 || !st) return;
    static bool logged[4] = {};
    if (!logged[chan]) { logged[chan] = true; LOG_INFO("WPAD: the game reads samples of channel {}", chan); }
    // a real remote's latest sample, else the one synthesised from the PC controller
    if (Gamepad_Type(chan) == PadType::RealWiiRemote)
        WiimoteReal_FillStatus(chan, st, Motion_GravityUnit(0));
    else
        Motion_FillStatus(chan, st, Connected(chan));
}

// void WPADGetAccGravityUnit(s32 chan, u32 type, WPADAcc* acc)
PPC_OVERRIDE(WPADGetAccGravityUnit)
{
    uint32_t acc = ctx.r[5];
    if (!acc) return;
    int16_t g = (int16_t)Motion_GravityUnit(ctx.r[4]);
    Write16(acc, (uint16_t)g);
    Write16(acc + 2, (uint16_t)g);
    Write16(acc + 4, (uint16_t)g);
}

// void WPADControlMotor(s32 chan, u32 command)
PPC_OVERRIDE(WPADControlMotor)
{
    int chan = (int)ctx.r[3];
    bool on = ctx.r[4] != 0;
    if (chan < 0 || chan > 3) return;
    if (on && (!g_config.rumble || !Gamepad_RumbleAllowed()))
    {
        static bool logged = false;
        if (!logged) { logged = true; LOG_INFO("WPAD: rumble suppressed (disabled, automated input, or window not focused)"); }
        on = false;
    }
    if (s_chan[chan].motor != on)
    {
        s_chan[chan].motor = on;
        // a real remote rumbles itself; otherwise the PC controller does
        if (Gamepad_Type(chan) == PadType::RealWiiRemote)
            WiimoteReal_SetRumble(chan, on);
        else
            Pad_SetRumble(chan, on ? 30000 : 0, on ? 20000 : 0);
    }
}

// Safety net: if the window loses focus while a motor runs, stop it (polled with input).
void WPAD_CheckRumble()
{
    bool any = false;
    for (auto& c : s_chan) any |= c.motor;
    if (any && !Gamepad_RumbleAllowed())
    {
        for (auto& c : s_chan) c.motor = false;
        Gamepad_StopRumble();
        for (int c = 0; c < 4; c++)
            if (Gamepad_Type(c) == PadType::RealWiiRemote) WiimoteReal_SetRumble(c, false);
    }
}

// s32 WPADGetInfoAsync(s32 chan, WPADInfo* info, WPADCallback cb)
PPC_OVERRIDE(WPADGetInfoAsync)
{
    int chan = (int)ctx.r[3];
    uint32_t info = ctx.r[4], cb = ctx.r[5];
    if (chan < 0 || chan > 3 || !Connected(chan))
    {
        ctx.r[3] = (uint32_t)WPAD_ERR_NO_CONTROLLER;
        return;
    }
    if (info)
    {
        // dpd, speaker, attach, lowBat, nearempty, battery, led, protocol, firmware
        Write32(info + 0, s_chan[chan].dpd ? 1 : 0);
        Write32(info + 4, s_chan[chan].speaker ? 1 : 0);
        Write32(info + 8, 1);
        Write32(info + 12, 0);
        Write32(info + 16, 0);
        Write8(info + 20, 4);
        Write8(info + 21, (uint8_t)(1 << chan));
        Write8(info + 22, 0);
        Write8(info + 23, 0);
    }
    if (cb) s_pending.push_back({ cb, (uint32_t)chan, (uint32_t)WPAD_ERR_NONE });
    ctx.r[3] = WPAD_ERR_NONE;
}

// u32 WPADGetDataFormat(s32 chan) (Dolphin's signature DB calls it WPADIsDpdEnabled)
PPC_OVERRIDE(WPADGetDataFormat)
{
    ctx.r[3] = s_chan[ctx.r[3] & 3].dataFormat;
}
// BOOL WPADIsDpdEnabled(s32 chan): what the game last asked of WPADControlDpd. Twilight
// Princess's KPAD compares this with whether it wants the pointer and sets the remote up
// again when they differ; an answer of always 1 made it redo that on every read (its
// sample ring was handed back and forth and the game never saw a button).
// It starts off, as a real remote's camera does: Angry Birds Trilogy asks "is it on?" before
// it calls KPADEnableDPD (8010364C), so an answer of on from the start meant it never asked
// for the pointer, KPAD kept the format without it (4) and the save-slot screen, which only
// takes the pointer, never saw where A was pressed.
PPC_OVERRIDE(WPADIsDpdEnabled) { ctx.r[3] = s_chan[ctx.r[3] & 3].dpd ? 1 : 0; }

// The sample writers (motion.cpp, wiimote_real.cpp) leave the IR dots out while this is off
bool WPAD_PointerOn(int chan) { return s_chan[chan & 3].dpd; }

// s32 WPADDisconnect(s32 chan)
PPC_OVERRIDE(WPADDisconnect)
{
    int chan = (int)(ctx.r[3] & 3);
    if (chan != 0 && !s_chan[chan].dropped)
    {
        LOG_INFO("WPAD: game disconnected controller {}", chan);
        s_chan[chan].dropped = true;
    }
    ctx.r[3] = WPAD_ERR_NONE;
}

// s32 WPADControlSpeaker(s32 chan, u32 command, WPADCallback cb)
// Commands complete asynchronously, in order; the speaker only counts as enabled
// (WPADIsSpeakerEnabled) once the ON command has completed, as with a real remote.
PPC_OVERRIDE(WPADControlSpeaker)
{
    uint32_t chan = ctx.r[3], cmd = ctx.r[4], cb = ctx.r[5];
    if (!Connected((int)chan))
    {
        ctx.r[3] = (uint32_t)WPAD_ERR_NO_CONTROLLER;
        return;
    }
    Chan& ch = s_chan[chan];
    int on = -1;
    if (cmd == 0) on = 0;
    else if (cmd == 1)
    {
        on = 1;
        ch.adpcmPred = 0;
        ch.adpcmStep = 127;
    }
    s_pending.push_back({ cb, chan, (uint32_t)WPAD_ERR_NONE, (int)chan, on });
    ctx.r[3] = WPAD_ERR_NONE;
}

// BOOL WPADCanSendStreamData(s32 chan)
PPC_OVERRIDE(WPADCanSendStreamData) { ctx.r[3] = Connected((int)ctx.r[3]) ? 1 : 0; }

// BOOL WPADIsMotorEnabled(void) / void WPADEnableMotor(BOOL): the real WPADInit
// caches SYSCONF BT.MOT (1)
static bool s_motorEnabled = true;
PPC_OVERRIDE(WPADIsMotorEnabled) { ctx.r[3] = s_motorEnabled ? 1 : 0; }
PPC_OVERRIDE(WPADEnableMotor) { s_motorEnabled = ctx.r[3] != 0; }

// u8 WPADGetSpeakerVolume(void): the real WPADInit caches SYSCONF BT.SPKV (0x58)
PPC_OVERRIDE(WPADGetSpeakerVolume) { ctx.r[3] = 0x58; }

// BOOL WPADIsSpeakerEnabled(s32 chan)
PPC_OVERRIDE(WPADIsSpeakerEnabled) { ctx.r[3] = s_chan[ctx.r[3] & 3].speaker ? 1 : 0; }

// s32 WPADSendStreamData(s32 chan, void* p, u16 len): Wii Remote speaker audio,
// 4-bit Yamaha ADPCM (decoder as in Dolphin's WiimoteEmu speaker), played on the PC.
PPC_OVERRIDE(WPADSendStreamData)
{
    int chan = (int)ctx.r[3] & 3;
    uint32_t p = ctx.r[4], len = ctx.r[5] & 0xFFFF;
    Chan& ch = s_chan[chan];
    static const int32_t kDiff[16] = { 1, 3, 5, 7, 9, 11, 13, 15, -1, -3, -5, -7, -9, -11, -13, -15 };
    static const int32_t kScale[16] = { 230, 230, 230, 230, 307, 409, 512, 614, 230, 230, 230, 230, 307, 409, 512, 614 };
    int16_t pcm[2 * 64];
    uint32_t n = 0;
    for (uint32_t i = 0; i < len && n + 2 <= std::size(pcm); i++)
    {
        uint8_t b = Read8(p + i);
        for (uint8_t nib : { (uint8_t)(b >> 4), (uint8_t)(b & 15) })
        {
            ch.adpcmPred = std::clamp(ch.adpcmPred + ch.adpcmStep * kDiff[nib] / 8, -32768, 32767);
            ch.adpcmStep = std::clamp((ch.adpcmStep * kScale[nib]) >> 8, 127, 24576);
            pcm[n++] = (int16_t)ch.adpcmPred;
        }
    }
    if (g_config.remoteSpeaker) AudioOut_PushSpeaker(chan, pcm, n);
    ctx.r[3] = WPAD_ERR_NONE;
}

// u8 WPADGetRadioSensitivity(s32 chan)
PPC_OVERRIDE(WPADGetRadioSensitivity) { ctx.r[3] = 100; }

// KPADReadEx-like core read: deliver due samples before KPAD reads.
PPC_OVERRIDE(KPADReadCore)
{
    WPAD_Pump(ctx, base);
    // RECOMP_LOGKPAD=1: log what KPAD hands the game (sample count and the held buttons, the
    // first word of each KPADStatus), whenever it changes. For checking a game's KPAD
    // version against the emulated samples.
    static const bool logKpad = getenv("RECOMP_LOGKPAD") != nullptr;
    uint32_t chan = ctx.r[3], buf = ctx.r[4];
    PPC_ORIGINAL(KPADReadCore);
    if (logKpad && chan < 4)
    {
        static int32_t lastN[4] = { -99, -99, -99, -99 };
        static uint32_t lastHold[4] = {};
        int32_t n = (int32_t)ctx.r[3];
        uint32_t hold = (n > 0 && buf) ? Read32(buf) : 0;
        if (n != lastN[chan] || hold != lastHold[chan])
        {
            LOG_INFO("KPAD: chan {} read {} -> hold {:08x}", chan, n, hold);
            lastN[chan] = n;
            lastHold[chan] = hold;
        }
    }
}

// s32 WPADSetDataFormat(s32 chan, u32 fmt)
PPC_OVERRIDE(WPADSetDataFormat)
{
    int chan = (int)ctx.r[3];
    if (chan < 0 || chan > 3 || !Connected(chan)) { ctx.r[3] = (uint32_t)WPAD_ERR_NO_CONTROLLER; return; }
    if (s_chan[chan].dataFormat != ctx.r[4])
        LOG_INFO("WPAD: channel {} data format {}", chan, ctx.r[4]);
    s_chan[chan].dataFormat = ctx.r[4];
    ctx.r[3] = WPAD_ERR_NONE;
}

// s32 WPADControlDpd(s32 chan, u32 command, WPADCallback cb)
PPC_OVERRIDE(WPADControlDpd)
{
    uint32_t chan = ctx.r[3], cb = ctx.r[5];
    bool on = ctx.r[4] != 0;   // WPAD_DPD_OFF is 0; the others pick a report size
    if (s_chan[chan & 3].dpd != on)
        LOG_INFO("WPAD: channel {} pointer {}", chan, on ? "on" : "off");
    s_chan[chan & 3].dpd = on;
    if (cb) s_pending.push_back({ cb, chan, (uint32_t)WPAD_ERR_NONE });
    ctx.r[3] = WPAD_ERR_NONE;
}

// s32 WPADControlLed(s32 chan, u8 pattern, WPADCallback cb): the player LEDs, a report to
// the remote; acknowledged at once like the other controls. The original queues the report
// in the WPAD library's channel state, which the HLE never sets up (WPADInit is replaced),
// so it wrote through a garbage pointer: Sonic Colors crashed in memset at boot.
PPC_OVERRIDE(WPADControlLed)
{
    uint32_t chan = ctx.r[3], cb = ctx.r[5];
    if (cb) s_pending.push_back({ cb, chan, (uint32_t)WPAD_ERR_NONE });
    ctx.r[3] = WPAD_ERR_NONE;
}

// s32 (WPAD control with callback, e.g. MotionPlus/BLC control) - acknowledge immediately
PPC_OVERRIDE(WPADControlExtension)
{
    uint32_t chan = ctx.r[3], cb = ctx.r[5];
    if (cb) s_pending.push_back({ cb, chan, (uint32_t)WPAD_ERR_NONE });
    ctx.r[3] = WPAD_ERR_NONE;
}

