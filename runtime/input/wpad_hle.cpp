// SPDX-License-Identifier: GPL-3.0-or-later
//
// What this file still takes from Aurora's lib/revolution/wpad/wpad.cpp
// (https://github.com/encounter/aurora, commit f77492f): the layout of the per-channel record,
// setters that hand back the callback they replace, the accept-connection flag (always on
// here), the status value 3, and reporting a connection before an extension change. Not from
// Aurora: when queued completions run (a request made from inside a callback finishes in the
// same pass) and what probing a bad channel answers (-1, device type 253) keep the behaviour
// this program had before its rewrite. Aurora's code is under this licence:
//
//   The MIT License
//
//   Copyright (c) 2022 Luke Street
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy
//   of this software and associated documentation files (the "Software"), to deal
//   in the Software without restriction, including without limitation the rights
//   to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
//   copies of the Software, and to permit persons to whom the Software is
//   furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all
//   copies or substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
//   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
//   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
//   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
//   SOFTWARE.
//
// Adapted for RecompArch: Aurora's host-side WPAD (native callbacks, host structs, an input
// provider) is turned into overrides of the game's own WPAD functions. Arguments come from
// the guest registers and pointers are big-endian guest memory; callbacks are guest functions
// called as recompiled code; samples are written by motion.cpp (emulated remote) or
// wiimote_real.cpp (real remote); guest timebase instead of host nanoseconds; presence from
// the player's controller type, with "dropped" channels coming back on a button press;
// samples at 200 Hz per channel from KPADRead and the old SDK's sample ring; DPD, speaker
// (with an ADPCM decoder), motor, LED and extension commands as the games need them. Aurora's
// sample building, observer, allocator and SYSCONF parts are not used.
//
// The Wii Remote's speaker data is Yamaha 4-bit ADPCM, decoded with the same predictor and
// step rules and tables as Dolphin's emulated Wii Remote speaker
// (Source/Core/Core/HW/WiimoteEmu/Speaker.cpp).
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
#include <array>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <utility>

// Delivers what is due to the game's WPAD callbacks (below; KPADReadCore runs it first).
void WPAD_Pump(PPCContext& ctx, uint8_t* base);

namespace
{
constexpr int kChannels = 4;

// Results and values of the SDK's WPAD interface
constexpr int32_t ERR_NONE = 0;
constexpr int32_t ERR_NO_CONTROLLER = -1;
constexpr uint32_t DEV_NOT_FOUND = 253;
constexpr uint32_t STATE_SETUP = 3;
constexpr uint32_t kStatusSize = 0x36;      // what the status writers write
constexpr uint8_t kSpeakerVolume = 0x58;    // the console's stored default

// Sample timing: the remote reports 200 times a second; a late caller gets at most 16 at once.
constexpr uint64_t kSamplesPerSecond = 200;
constexpr uint32_t kMaxCatchUp = 16;
constexpr float kSampleSeconds = 1.0f / kSamplesPerSecond;

// The speaker's ADPCM decoder state (restarted when the game turns the speaker on).
struct AdpcmState
{
    int32_t predictor = 0;
    int32_t step = 127;
};

// Everything known about one remote channel.
struct Channel
{
    uint32_t sampling = 0, connect = 0, extension = 0;   // guest callbacks, 0 = none
    bool reportedConnected = false;     // what the connect callback was last told
    uint32_t reportedExtension = 0;     // what the extension callback was last told
    uint32_t format = 5;                // data format (WPADSetDataFormat)
    bool motor = false;
    bool dpd = false;                   // pointer camera on
    bool speaker = false;
    AdpcmState adpcm;
    bool fed = false;                   // a sample was delivered to the sampling callback
    uint64_t lastSample = 0;            // timebase of the last delivered sample
    bool dropped = false;               // WPADDisconnect: off until a button is pressed
    bool loggedRead = false, loggedSamplingSet = false, loggedConnectSet = false;
};

// The old SDK's automatic sample ring (WPADSetAutoSamplingBuf).
struct Ring
{
    uint32_t buf = 0, count = 0;
    int32_t newest = -1;
    bool started = false;
    uint64_t lastSample = 0;
};

// A request to finish later, from the next connections pass: the guest callback (0 = none),
// its two arguments and, for WPADControlSpeaker, the speaker state it sets (-1 = none).
struct Completion
{
    uint32_t callback;
    uint32_t chan;
    uint32_t result;
    int speaker = -1;
};

std::array<Channel, kChannels> s_channels;
std::array<Ring, kChannels> s_rings;
std::deque<Completion> s_completions;
bool s_initialized = false;
bool s_updating = false;              // a pass is running (no nesting)
// WPAD_PollConnections runs at most every 10 ms: the timebase at which the next poll may go
// ahead. One deadline for the whole run (WPAD_ProgramSwitched leaves it alone).
uint64_t s_pollDeadline = 0;
bool s_rumbleAllowed = true;
bool s_acceptConnection = true;       // (no game we override sets it; kept as Aurora has it)
bool s_loggedRumbleBlocked = false, s_loggedRingRead = false;

bool Valid(int32_t chan) { return chan >= 0 && chan < kChannels; }

uint64_t SamplePeriod() { return TB_FREQ / kSamplesPerSecond; }

bool IsReal(int chan) { return Gamepad_Type(chan) == PadType::RealWiiRemote; }

// Whether the game should see a remote on this channel now.
bool Present(int chan)
{
    if (!Valid(chan)) return false;
    switch (Gamepad_Type(chan))
    {
    case PadType::RealWiiRemote:
        return WiimoteReal_IsConnected(chan);
    case PadType::WiiRemote:
    {
        if (!Gamepad_IsConnected(chan)) return false;
        Channel& c = s_channels[chan];
        if (c.dropped)
        {
            GamepadState pad;
            Gamepad_Poll(chan, pad);
            if (pad.buttons == 0) return false;
            c.dropped = false;
            LOG_INFO("WPAD: remote {} is back (a button was pressed)", chan + 1);
        }
        return true;
    }
    default:
        return false;
    }
}

// WPAD's device type of a present channel: 0 remote alone, 1 Nunchuk, 2 Classic Controller.
uint32_t DeviceType(int chan)
{
    if (IsReal(chan))
    {
        switch (WiimoteReal_Extension(chan))
        {
        case RealExt::Nunchuk: return 1;
        case RealExt::Classic: return 2;
        default: return 0;
        }
    }
    return Motion_DeviceType(chan);
}

// Calls a guest callback as recompiled code would, on a stack below the current one, and
// leaves the caller's registers as they were.
void RunRecompiledCallback(PPCContext& ctx, uint8_t* base, uint32_t func, uint32_t arg0, uint32_t arg1)
{
    PPCContext saved = ctx;
    ctx.r[1] -= 0x100;
    ctx.r[3] = arg0;
    ctx.r[4] = arg1;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, func);
    ctx = saved;
}

void Queue(uint32_t callback, uint32_t chan, uint32_t result, int speaker = -1)
{
    s_completions.push_back({ callback, chan, result, speaker });
}

// Connect and extension changes since the last report, connect first (as Aurora orders them).
void ConnectionsPass(PPCContext& ctx, uint8_t* base)
{
    for (int chan = 0; chan < kChannels; chan++)
    {
        Channel& c = s_channels[chan];
        bool present = Present(chan) && (s_acceptConnection || c.reportedConnected);
        if (c.connect && present != c.reportedConnected)
        {
            c.reportedConnected = present;
            if (!present) c.reportedExtension = 0;
            LOG_INFO("WPAD: remote {} {}", chan + 1, present ? "connected" : "disconnected");
            RunRecompiledCallback(ctx, base, c.connect, (uint32_t)chan, present ? (uint32_t)ERR_NONE : (uint32_t)ERR_NO_CONTROLLER);
        }
        if (present && c.extension)
        {
            uint32_t type = DeviceType(chan);
            if (type != c.reportedExtension)
            {
                c.reportedExtension = type;
                LOG_INFO("WPAD: remote {} reports extension type {}", chan + 1, type);
                RunRecompiledCallback(ctx, base, c.extension, (uint32_t)chan, type);
            }
        }
    }
}

// Drains the queue in arrival order. A request that a callback adds while this runs lands at
// the back and is finished in this same pass, after everything that was already waiting.
void RunCompletions(PPCContext& ctx, uint8_t* base)
{
    while (!s_completions.empty())
    {
        // take a copy and pop first, so the callback may push new entries safely
        Completion done = s_completions.front();
        s_completions.pop_front();
        if (done.speaker >= 0) s_channels[done.chan & 3].speaker = done.speaker != 0;
        if (done.callback) RunRecompiledCallback(ctx, base, done.callback, done.chan, done.result);
    }
}

// A motor left running while rumble isn't allowed (the window lost focus, input became
// scripted) is stopped, on the PC pads and on real remotes.
void RumbleSafetyCheck()
{
    bool anyOn = false;
    for (const Channel& c : s_channels) anyOn = anyOn || c.motor;
    if (!anyOn || Gamepad_RumbleAllowed()) return;
    for (Channel& c : s_channels) c.motor = false;
    Gamepad_StopRumble();
    for (int chan = 0; chan < kChannels; chan++)
        if (IsReal(chan)) WiimoteReal_SetRumble(chan, false);
}

// Sets a channel's motor, on the real remote or on the player's PC controller.
void SetMotor(int chan, bool on)
{
    Channel& c = s_channels[chan];
    if (c.motor == on) return;
    c.motor = on;
    if (IsReal(chan))
        WiimoteReal_SetRumble(chan, on);
    else
    {
        // no real remote here: the player's PC pad shakes in its place
        uint16_t lowMotorStrength = 0;
        uint16_t highMotorStrength = 0;
        if (on)
        {
            lowMotorStrength = 30000;
            highMotorStrength = 20000;
        }
        Pad_SetRumble(chan, Gamepad_RumbleStrength(lowMotorStrength), Gamepad_RumbleStrength(highMotorStrength));
    }
}

// How many samples are due on a clock that should tick at 200 Hz; moves the clock on by them.
uint32_t DueSamples(bool& started, uint64_t& last, uint64_t now)
{
    uint64_t period = SamplePeriod();
    if (!started || now < last || now - last > kMaxCatchUp * period)
    {
        started = true;
        last = now - period;
    }
    uint32_t due = 0;
    while (due < kMaxCatchUp && now - last >= period)
    {
        last += period;
        due++;
    }
    return due;
}

// Bytes of one ring entry in a data format.
uint32_t RingEntrySize(uint32_t format)
{
    if (format <= 2) return 0x2A;
    if (format <= 5) return 0x32;
    if (format <= 8) return 0x5A;
    return 0x36;
}

// One sample of a channel at st: a real remote's report, or the emulated remote moved on by
// one sample period.
void WriteRingSample(int chan, uint32_t st)
{
    if (IsReal(chan))
    {
        WiimoteReal_FillStatus(chan, st, Motion_GravityUnit(0));
        return;
    }
    Motion_Step(chan, kSampleSeconds);
    Motion_FillStatus(chan, st, Present(chan));
}

// Yamaha ADPCM: one 4-bit code to the next 16-bit sample.
int16_t DecodeNibble(AdpcmState& s, uint8_t code)
{
    static const int32_t kDelta[16] = { 1, 3, 5, 7, 9, 11, 13, 15, -1, -3, -5, -7, -9, -11, -13, -15 };
    static const int32_t kStepScale[16] = { 230, 230, 230, 230, 307, 409, 512, 614,
                                            230, 230, 230, 230, 307, 409, 512, 614 };
    s.predictor = std::clamp(s.predictor + s.step * kDelta[code & 15] / 8, -32768, 32767);
    s.step = std::clamp((s.step * kStepScale[code & 15]) >> 8, 127, 24576);
    return (int16_t)s.predictor;
}

// The KPAD log (RECOMP_LOGKPAD): last count and first word seen per channel.
struct KpadSeen
{
    bool any = false;
    int32_t count = 0;
    uint32_t word = 0;
};
std::array<KpadSeen, kChannels> s_kpadSeen;
}   // namespace

bool WPAD_PointerOn(int chan)
{
    return s_channels[chan & 3].dpd;
}

PPC_OVERRIDE(WPADSetAutoSamplingBuf)
{
    int chan = ctx.r[3] & 3;
    uint32_t buf = ctx.r[4];
    Ring& ring = s_rings[chan];
    ring = Ring{};
    ring.buf = buf;
    ring.count = buf ? ctx.r[5] : 0;
    LOG_INFO("WPAD: remote {} sample ring at {:08X}, {} entries", chan + 1, ring.buf, ring.count);
}

PPC_OVERRIDE(WPADGetLatestIndexInBuf)
{
    int chan = ctx.r[3] & 3;
    if (!s_loggedRingRead)
    {
        s_loggedRingRead = true;
        LOG_INFO("WPAD: the game reads its remotes from the sample ring");
    }
    Ring& ring = s_rings[chan];
    if (ring.buf && ring.count)
    {
        uint32_t size = RingEntrySize(s_channels[chan].format);
        uint32_t due = DueSamples(ring.started, ring.lastSample, Timebase_Now());
        for (uint32_t n = 0; n < due; n++)
        {
            uint32_t index = (uint32_t)(ring.newest + 1) % ring.count;
            uint32_t entry = ring.buf + index * size;
            // the writers fill 0x36 bytes; past a smaller entry they belong to the next one
            uint8_t keep[kStatusSize];
            uint32_t spill = size < kStatusSize ? kStatusSize - size : 0;
            if (spill) std::memcpy(keep, GuestPtr(entry + size), spill);
            WriteRingSample(chan, entry);
            if (spill) std::memcpy(GuestPtr(entry + size), keep, spill);
            ring.newest = (int32_t)index;
        }
    }
    ctx.r[3] = (uint32_t)std::max(ring.newest, 0);
}

PPC_OVERRIDE(WPADInit)
{
    s_initialized = true;
    LOG_INFO("WPAD: initialised (Wii Remotes handled by the runtime)");
}

PPC_OVERRIDE(WPADGetStatus)
{
    ctx.r[3] = STATE_SETUP;
}

PPC_OVERRIDE(WPADProbe)
{
    int32_t chan = (int32_t)ctx.r[3];
    uint32_t typeOut = ctx.r[4];
    int32_t result = ERR_NONE;
    uint32_t type = DEV_NOT_FOUND;
    // a channel number outside 0-3 answers like an empty channel (Present() is false for it)
    if (!Present(chan))
        result = ERR_NO_CONTROLLER;
    else
        type = DeviceType(chan);
    if (typeOut) Write32(typeOut, type);
    ctx.r[3] = (uint32_t)result;
}

PPC_OVERRIDE(WPADSetSamplingCallback)
{
    int chan = ctx.r[3] & 3;
    Channel& c = s_channels[chan];
    uint32_t callback = ctx.r[4];
    if (callback && !c.loggedSamplingSet)
    {
        c.loggedSamplingSet = true;
        LOG_INFO("WPAD: remote {} sampling callback {:08X}", chan + 1, callback);
    }
    ctx.r[3] = std::exchange(c.sampling, callback);
}

PPC_OVERRIDE(WPADSetConnectCallback)
{
    int chan = ctx.r[3] & 3;
    Channel& c = s_channels[chan];
    uint32_t callback = ctx.r[4];
    if (callback && !c.loggedConnectSet)
    {
        c.loggedConnectSet = true;
        LOG_INFO("WPAD: remote {} connect callback {:08X}", chan + 1, callback);
    }
    // a remote that is there is announced to the new callback on the next pass
    c.reportedConnected = false;
    ctx.r[3] = std::exchange(c.connect, callback);
}

PPC_OVERRIDE(WPADSetExtensionCallback)
{
    int chan = ctx.r[3] & 3;
    Channel& c = s_channels[chan];
    c.reportedExtension = 0;
    ctx.r[3] = std::exchange(c.extension, ctx.r[4]);
}

PPC_OVERRIDE(WPADRead)
{
    int32_t chan = (int32_t)ctx.r[3];
    uint32_t status = ctx.r[4];
    if (!Valid(chan) || !status) return;
    Channel& c = s_channels[chan];
    if (!c.loggedRead)
    {
        c.loggedRead = true;
        LOG_INFO("WPAD: the game reads remote {} with WPADRead", chan + 1);
    }
    if (IsReal(chan))
        WiimoteReal_FillStatus(chan, status, Motion_GravityUnit(0));
    else
        Motion_FillStatus(chan, status, Present(chan));
}

PPC_OVERRIDE(WPADGetAccGravityUnit)
{
    uint32_t type = ctx.r[4];
    uint32_t acc = ctx.r[5];
    if (!acc) return;
    uint16_t unit = (uint16_t)(int16_t)Motion_GravityUnit(type);
    Write16(acc + 0, unit);
    Write16(acc + 2, unit);
    Write16(acc + 4, unit);
}

PPC_OVERRIDE(WPADControlMotor)
{
    int32_t chan = (int32_t)ctx.r[3];
    if (!Valid(chan)) return;
    bool on = ctx.r[4] != 0;
    if (on && (!g_config.rumble || !Gamepad_RumbleAllowed()))
    {
        if (!s_loggedRumbleBlocked)
        {
            s_loggedRumbleBlocked = true;
            LOG_INFO("WPAD: rumble asked for while it is off or not allowed now; ignored");
        }
        on = false;
    }
    SetMotor(chan, on);
}

PPC_OVERRIDE(WPADEnableMotor)
{
    s_rumbleAllowed = ctx.r[3] != 0;
}

PPC_OVERRIDE(WPADIsMotorEnabled)
{
    ctx.r[3] = s_rumbleAllowed ? 1 : 0;
}

PPC_OVERRIDE(WPADGetInfoAsync)
{
    int32_t chan = (int32_t)ctx.r[3];
    uint32_t info = ctx.r[4];
    uint32_t callback = ctx.r[5];
    if (!Valid(chan) || !Present(chan))
    {
        ctx.r[3] = (uint32_t)ERR_NO_CONTROLLER;
        return;
    }
    if (info)
    {
        const Channel& c = s_channels[chan];
        Write32(info + 0, c.dpd ? 1 : 0);
        Write32(info + 4, c.speaker ? 1 : 0);
        Write32(info + 8, 1);              // attached
        Write32(info + 12, 0);             // battery low
        Write32(info + 16, 0);             // battery near empty
        Write8(info + 20, 4);              // battery level (full)
        Write8(info + 21, (uint8_t)(1u << chan));   // player LED
        Write8(info + 22, 0);              // protocol
        Write8(info + 23, 0);              // firmware
    }
    if (callback) Queue(callback, (uint32_t)chan, ERR_NONE);
    ctx.r[3] = ERR_NONE;
}

PPC_OVERRIDE(WPADGetDataFormat)
{
    ctx.r[3] = s_channels[ctx.r[3] & 3].format;
}

PPC_OVERRIDE(WPADDisconnect)
{
    // games pass 0-3; other numbers are folded onto a channel (7 and -1 -> 3, 4 -> 0), and
    // channel 0 is never dropped
    int chan = ctx.r[3] & 3;
    if (chan != 0)
    {
        Channel& c = s_channels[chan];
        if (!c.dropped)
        {
            c.dropped = true;
            LOG_INFO("WPAD: the game disconnected remote {}; it comes back on a button press", chan + 1);
        }
        // the motor is left as it is: the rumble safety check and later WPADControlMotor
        // calls still govern it
    }
    ctx.r[3] = ERR_NONE;
}

PPC_OVERRIDE(WPADControlSpeaker)
{
    int32_t chan = (int32_t)ctx.r[3];
    uint32_t command = ctx.r[4];
    uint32_t callback = ctx.r[5];
    if (!Present(chan))
    {
        ctx.r[3] = (uint32_t)ERR_NO_CONTROLLER;
        return;
    }
    int change = -1;
    if (command == 0)
        change = 0;
    else if (command == 1)
    {
        change = 1;
        s_channels[chan].adpcm = AdpcmState{};
    }
    Queue(callback, (uint32_t)chan, ERR_NONE, change);
    ctx.r[3] = ERR_NONE;
}

PPC_OVERRIDE(WPADIsSpeakerEnabled)
{
    ctx.r[3] = s_channels[ctx.r[3] & 3].speaker ? 1 : 0;
}

PPC_OVERRIDE(WPADCanSendStreamData)
{
    ctx.r[3] = Present((int32_t)ctx.r[3]) ? 1 : 0;
}

PPC_OVERRIDE(WPADGetSpeakerVolume)
{
    ctx.r[3] = kSpeakerVolume;
}

PPC_OVERRIDE(WPADSendStreamData)
{
    int chan = ctx.r[3] & 3;
    uint32_t data = ctx.r[4];
    uint32_t bytes = ctx.r[5] & 0xFFFF;
    int16_t pcm[128];
    uint32_t samples = 0;
    AdpcmState& state = s_channels[chan].adpcm;
    for (uint32_t i = 0; i < bytes && samples + 2 <= 128; i++)
    {
        uint8_t b = Read8(data + i);
        pcm[samples++] = DecodeNibble(state, b >> 4);
        pcm[samples++] = DecodeNibble(state, b & 15);
    }
    if (g_config.remoteSpeaker && samples) AudioOut_PushSpeaker(chan, pcm, samples);
    ctx.r[3] = ERR_NONE;
}

PPC_OVERRIDE(KPADReadCore)
{
    static const bool s_logKpad = std::getenv("RECOMP_LOGKPAD") != nullptr;
    uint32_t chan = ctx.r[3];
    uint32_t buf = ctx.r[4];
    WPAD_Pump(ctx, base);
    PPC_ORIGINAL(KPADReadCore);
    if (s_logKpad && chan < (uint32_t)kChannels)
    {
        int32_t count = (int32_t)ctx.r[3];
        uint32_t word = (count > 0 && buf) ? Read32(buf) : 0;
        KpadSeen& seen = s_kpadSeen[chan];
        if (!seen.any || seen.count != count || seen.word != word)
        {
            seen = { true, count, word };
            LOG_INFO("KPAD: remote {} read returned {}, first word {:08X}", chan + 1, count, word);
        }
    }
}

PPC_OVERRIDE(WPADSetDataFormat)
{
    int32_t chan = (int32_t)ctx.r[3];
    uint32_t format = ctx.r[4];
    if (!Valid(chan) || !Present(chan))
    {
        ctx.r[3] = (uint32_t)ERR_NO_CONTROLLER;
        return;
    }
    Channel& c = s_channels[chan];
    if (c.format != format) LOG_INFO("WPAD: remote {} data format {} -> {}", chan + 1, c.format, format);
    // (the sample ring is kept: Twilight Princess sets the format after the ring)
    c.format = format;
    ctx.r[3] = ERR_NONE;
}

PPC_OVERRIDE(WPADControlDpd)
{
    int chan = ctx.r[3] & 3;
    bool on = ctx.r[4] != 0;
    uint32_t callback = ctx.r[5];
    Channel& c = s_channels[chan];
    if (c.dpd != on) LOG_INFO("WPAD: remote {} pointer camera {}", chan + 1, on ? "on" : "off");
    c.dpd = on;
    // the setting goes to chan & 3, but the callback gets the channel number as the game passed it
    if (callback) Queue(callback, ctx.r[3], ERR_NONE);
    ctx.r[3] = ERR_NONE;
}

PPC_OVERRIDE(WPADIsDpdEnabled)
{
    ctx.r[3] = s_channels[ctx.r[3] & 3].dpd ? 1 : 0;
}

PPC_OVERRIDE(WPADGetRadioSensitivity)
{
    ctx.r[3] = 100;
}

PPC_OVERRIDE(WPADControlLed)
{
    // acknowledged only: the SDK's own version writes into state the runtime never builds
    uint32_t callback = ctx.r[5];
    if (callback) Queue(callback, ctx.r[3], ERR_NONE);
    ctx.r[3] = ERR_NONE;
}

PPC_OVERRIDE(WPADControlExtension)
{
    uint32_t callback = ctx.r[5];
    if (callback) Queue(callback, ctx.r[3], ERR_NONE);
    ctx.r[3] = ERR_NONE;
}

void WPAD_PollConnections(PPCContext& ctx, uint8_t* base)
{
    if (!s_initialized || s_updating) return;
    uint64_t now = Timebase_Now();
    // not due yet (also while a timebase that went backwards is still below the deadline)
    if (now < s_pollDeadline) return;
    s_pollDeadline = now + TB_FREQ / 100;   // set before the "anything to do" test below
    bool work = !s_completions.empty();
    for (const Channel& c : s_channels) work = work || c.connect || c.extension;
    if (!work) return;
    s_updating = true;
    uint32_t msr = ctx.msr;
    ctx.msr &= ~MSR_EE;   // no interrupts while the game's callbacks run from here
    ConnectionsPass(ctx, base);
    RunCompletions(ctx, base);
    ctx.msr = msr;
    s_updating = false;
}

void WPAD_ProgramSwitched()
{
    s_channels = {};
    s_rings = {};
    s_completions.clear();
    s_initialized = false;
    s_kpadSeen = {};
}

void WPAD_Pump(PPCContext& ctx, uint8_t* base)
{
    bool nested = s_updating;
    s_updating = true;
    RumbleSafetyCheck();
    ConnectionsPass(ctx, base);
    RunCompletions(ctx, base);
    uint64_t now = Timebase_Now();
    for (int chan = 0; chan < kChannels; chan++)
    {
        Channel& c = s_channels[chan];
        if (!c.sampling || !Present(chan)) continue;
        if (!c.fed) LOG_INFO("WPAD: feeding remote {} samples to its sampling callback", chan + 1);
        uint32_t due = DueSamples(c.fed, c.lastSample, now);
        for (uint32_t n = 0; n < due; n++)
        {
            if (!IsReal(chan)) Motion_Step(chan, kSampleSeconds);
            RunRecompiledCallback(ctx, base, c.sampling, (uint32_t)chan, 0);
        }
    }
    s_updating = nested;
}
