// SPDX-License-Identifier: GPL-3.0-or-later
// What a recompiled Vita program sees and hears of the outside: the screen's rhythm, buttons, both touch surfaces, motion and sound.
// Written from VitaSDK's public headers (names, numbers, structures) and from what its samples expect.
//
// All of it follows the core's clock, never the PC's: the screen's beat, the moment a button is looked at, how long a block of sound
// plays. So a run with the same input is the same run on every PC; keeping pace with the real screen and loudspeaker is the host's part.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "vita_system.h"

namespace vita
{
namespace
{
using K = VitaKernel;
using C = VitaCpu;
using System = K::System;

constexpr uint32_t kPadArgument = 0x80340001, kPadMode = 0x80340022, kTouchArgument = 0x80350001;
constexpr uint32_t kSoundPort = 0x80260003, kSoundPointer = 0x80260004, kSoundFull = 0x80260005, kSoundSize = 0x80260006, kSoundFormat = 0x80260007,
                   kSoundRate = 0x80260008, kSoundVolume = 0x80260009, kSoundType = 0x8026000A, kSoundConfig = 0x8026000C;
constexpr int kLoudest = 32768;

// ---- the screen's beat ----
// Beat n begins at n * kBeat. Buttons and touches are looked at once a beat
uint64_t Beat(K& k) { return k.Cycles() / K::kBeat; }
uint32_t BeatCount(K& k, C&) { return (uint32_t)Beat(k); }
void WaitBeat(K& k, uint64_t beat) { if (beat > Beat(k)) k.SleepUntil(beat * K::kBeat); }
uint32_t NextBeat(K& k, C&) { WaitBeat(k, Beat(k) + 1); return 0; }
uint32_t BeatsOn(K& k, C& c) { WaitBeat(k, Beat(k) + std::max(c.r[0], 1u)); return 0; }
// The picture given last is shown from the beat after it was given. (0: none was given yet, so there is nothing to wait for)
uint32_t PictureShown(K& k, C&) { WaitBeat(k, k.Sys().pictureBeat); return 0; }
uint32_t PictureShownFor(K& k, C& c) { WaitBeat(k, k.Sys().pictureBeat ? k.Sys().pictureBeat - 1 + std::max(c.r[0], 1u) : 0); return 0; }
uint32_t RefreshRate(K& k, C& c) { return k.memory.Write(c.r[0], 59.94005994f) ? 0 : kErrorIllegalAddress; }

// ---- buttons ----
bool FillPad(K& k, uint32_t to, uint32_t count, uint64_t beat, bool pressedIsZero)
{
    if (!k.memory.Has(to, 32 * count)) return false;
    const System::Pad pad = k.Sys().pad ? k.Sys().pad(beat) : System::Pad{};
    uint8_t out[32]{};
    const uint64_t time = beat * K::kBeat / K::kCyclesPerUs;
    const uint32_t buttons = pressedIsZero ? ~pad.buttons : pad.buttons;
    const bool sticks = k.Sys().padMode != 0;           // without the analogue mode the sticks rest
    const uint8_t rest[4] = {128, 128, 128, 128}, moved[4] = {pad.lx, pad.ly, pad.rx, pad.ry};
    std::memcpy(out, &time, 8);
    std::memcpy(out + 8, &buttons, 4);
    std::memcpy(out + 12, sticks ? moved : rest, 4);
    // (only the newest look is kept; a program that asks for older ones gets one)
    std::memcpy(k.memory.At(to, 32), out, 32);
    return true;
}
template <bool Zero> uint32_t PeekPad(K& k, C& c)
{
    if (c.r[0] > 4 || !c.r[2] || c.r[2] > 64) return kPadArgument;
    return FillPad(k, c.r[1], 1, Beat(k), Zero) ? 1 : kPadArgument;
}
// As Peek, but each look only once: who comes back too early sleeps until the next one
template <bool Zero> uint32_t ReadPad(K& k, C& c)
{
    if (c.r[0] > 4 || !c.r[2] || c.r[2] > 64 || !k.memory.Has(c.r[1], 32)) return kPadArgument;
    auto& last = k.Sys().padRead;
    const uint64_t now = Beat(k);
    if (now > last)
    {
        last = now;
        FillPad(k, c.r[1], 1, now, Zero);
        return 1;
    }
    const uint64_t beat = ++last;
    k.SleepUntil(beat * K::kBeat, 1, [&k, to = c.r[1], beat] { FillPad(k, to, 1, beat, Zero); });
    return 1;
}
uint32_t SetPadMode(K& k, C& c)
{
    if (c.r[0] > 2) return kPadMode;
    const uint32_t before = k.Sys().padMode;
    k.Sys().padMode = c.r[0];
    return before;
}
uint32_t GetPadMode(K& k, C& c) { return k.memory.Write(c.r[0], k.Sys().padMode) ? 0 : kPadArgument; }
uint32_t PadPorts(K& k, C& c)
{
    uint8_t* to = (uint8_t*)k.memory.At(c.r[0], 16);
    if (!to) return kPadArgument;
    std::memset(to, 0, 16);
    to[0] = 1;                      // the console's own buttons
    return 0;
}
uint32_t OnePadOnly(K&, C&) { return 0; }

// ---- touch: 0 the screen, 1 the back. Two steps for each of the screen's points ----
uint32_t SetTouch(K& k, C& c)
{
    if (c.r[0] > 1 || c.r[1] > 1) return kTouchArgument;
    k.Sys().touchOn[c.r[0]] = c.r[1] != 0;
    return 0;
}
uint32_t GetTouch(K& k, C& c) { return c.r[0] < 2 && k.memory.Write<uint32_t>(c.r[1], k.Sys().touchOn[c.r[0]]) ? 0 : kTouchArgument; }
template <bool On> uint32_t TouchForce(K& k, C& c)
{
    if (c.r[0] > 1) return kTouchArgument;
    k.Sys().touchForce[c.r[0]] = On;
    return 0;
}
uint32_t FillTouch(K& k, uint32_t surface, uint32_t address, uint64_t beat)
{
    uint8_t* to = (uint8_t*)k.memory.At(address, 144);
    if (!to) return kTouchArgument;
    std::memset(to, 0, 144);
    const uint64_t time = beat * K::kBeat / K::kCyclesPerUs;
    std::vector<System::Touch> touches;
    if (k.Sys().touchOn[surface] && k.Sys().touch) touches = k.Sys().touch((int)surface, beat);
    if (k.HasEnded()) return 0;
    const uint32_t count = (uint32_t)std::min<size_t>(touches.size(), surface ? 4 : 6);
    std::memcpy(to, &time, 8);
    std::memcpy(to + 12, &count, 4);
    for (uint32_t i = 0; i < count; i++)
    {
        uint8_t* r = to + 16 + 16 * i;
        const System::Touch& t = touches[i];
        r[0] = t.id;
        r[1] = k.Sys().touchForce[surface] ? t.force : 0;
        std::memcpy(r + 2, &t.x, 2);
        std::memcpy(r + 4, &t.y, 2);
    }
    return 1;
}
bool TouchAsked(const C& c) { return c.r[0] < 2 && c.r[2] && c.r[2] <= 64; }
uint32_t PeekTouch(K& k, C& c) { return TouchAsked(c) ? FillTouch(k, c.r[0], c.r[1], Beat(k)) : kTouchArgument; }
// As Peek, but each look at a surface only once (VitaSDK's touch.h calls it blocking): as with the buttons
uint32_t ReadTouch(K& k, C& c)
{
    if (!TouchAsked(c) || !k.memory.Has(c.r[1], 144)) return kTouchArgument;
    const uint32_t surface = c.r[0], to = c.r[1];
    auto& last = k.Sys().touchRead[surface];
    const uint64_t now = Beat(k);
    if (now > last) return FillTouch(k, surface, to, last = now);
    const uint64_t beat = ++last;
    k.SleepUntil(beat * K::kBeat, 1, [&k, surface, to, beat] { FillTouch(k, surface, to, beat); });
    return 1;
}
uint32_t TouchPanel(K& k, C& c)
{
    uint8_t* to = c.r[0] < 2 ? (uint8_t*)k.memory.At(c.r[1], 48) : nullptr;
    if (!to) return kTouchArgument;
    // The area that feels, and the part of it the picture covers: 0 to 1919 and 0 to 1087 (documentation of the Rust crate vita-input, MIT, for the
    // front; vita-moonlight's src/input/vita.c counts on them for both). On the console the back is said to feel nothing at its upper and lower edge.
    // No public source for those numbers was found, and our touches come from a host that uses all of it, so both say the same
    const int16_t area[8] = {0, 0, 1919, 1087, 0, 0, 1919, 1087};
    std::memset(to, 0, 48);
    std::memcpy(to, area, 16);
    to[16] = 1;
    to[17] = 128;
    return 0;
}

// ---- motion ----
// The host says how the console is held and moved; without a host it lies flat and still
uint32_t MotionOn(K& k, C&) { k.Sys().motionOn = true; return 0; }
uint32_t MotionOff(K& k, C&) { k.Sys().motionOn = false; return 0; }
System::Motion MotionNow(K& k) { return k.Sys().motionOn && k.Sys().motion ? k.Sys().motion(Beat(k)) : System::Motion{}; }
// The one of the six main directions that points down, as a vector of length 1
void MainDirection(const System::Motion& m, float (&out)[3])
{
    int most = 0;
    for (int i = 1; i < 3; i++)
        if (std::fabs(m.acceleration[i]) > std::fabs(m.acceleration[most])) most = i;
    for (int i = 0; i < 3; i++) out[i] = i != most || m.acceleration[i] == 0 ? 0.0f : m.acceleration[i] < 0 ? -1.0f : 1.0f;
}
uint32_t MotionState(K& k, C& c)
{
    uint8_t* to = (uint8_t*)k.memory.At(c.r[0], 0xF8);
    if (!to) return kErrorIllegalAddress;
    const System::Motion m = MotionNow(k);
    const float x = m.turn[0], y = m.turn[1], z = m.turn[2], w = m.turn[3];
    const float matrix[16] = {1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w), 0, 2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w), 0,
                              2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y), 0, 0, 0, 0, 1};
    const uint64_t time = k.Now();
    const uint32_t shortTime = (uint32_t)time;
    std::memset(to, 0, 0xF8);
    std::memcpy(to, &shortTime, 4);
    std::memcpy(to + 4, m.acceleration, 12);
    std::memcpy(to + 16, m.rotation, 12);
    std::memcpy(to + 40, m.turn, 16);
    std::memcpy(to + 56, matrix, 64);
    std::memcpy(to + 120, matrix, 64);                  // (no compass: north is where the console pointed at first)
    float down[3];
    MainDirection(m, down);
    std::memcpy(to + 188, down, 12);
    std::memcpy(to + 200, &time, 8);
    to[244] = 1;                                        // the compass isn't used
    return 0;
}
uint32_t MotionSensor(K& k, C& c)
{
    const uint32_t count = c.r[1];
    uint8_t* to = count && count <= 64 ? (uint8_t*)k.memory.At(c.r[0], 64 * count) : nullptr;
    if (!to) return kErrorIllegalAddress;
    const System::Motion m = MotionNow(k);
    const uint64_t time = k.Now();
    const uint32_t shortTime = (uint32_t)time;
    std::memset(to, 0, 64 * (size_t)count);
    for (uint32_t i = 0; i < count; i++, to += 64)
    {
        const uint32_t number = ++k.Sys().motionCount;
        std::memcpy(to, m.acceleration, 12);
        std::memcpy(to + 12, m.rotation, 12);
        std::memcpy(to + 36, &shortTime, 4);
        std::memcpy(to + 40, &number, 4);
        std::memcpy(to + 48, &time, 8);
    }
    return 0;
}
uint32_t BasicOrientation(K& k, C& c)
{
    float out[3];
    MainDirection(MotionNow(k), out);
    void* to = k.memory.At(c.r[0], 12);
    if (!to) return kErrorIllegalAddress;
    std::memcpy(to, out, 12);
    return 0;
}
// Settings: kept and given back, so that a program finds what it chose. They change nothing yet
template <int Which> uint32_t SetMotion(K& k, C& c) { k.Sys().motionSettings[Which] = c.r[0]; return 0; }
template <int Which> uint32_t GetMotion(K& k, C&) { return k.Sys().motionSettings[Which]; }
template <uint32_t On> uint32_t Compass(K& k, C&) { k.Sys().motionSettings[3] = On; return 0; }
uint32_t SetAngle(K& k, C& c) { k.Sys().motionAngle = c.s[0]; return 0; }       // (a number with a point travels in s0)
uint32_t GetAngle(K& k, C& c) { c.s[0] = k.Sys().motionAngle; return c.r[0]; }
uint32_t Nothing(K&, C&) { return 0; }

// ---- sound ----
// One block plays and one waits behind it. A program that gives a third sleeps until the first is through: that is its clock
uint64_t Length(const System::Sound& s, uint64_t frames) { return frames * (K::kCyclesPerUs * 1000000) / s.rate; }
bool RateThere(int rate, bool main)
{
    if (main) return rate == 48000;
    for (const int r : {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000})
        if (r == rate) return true;
    return false;
}
bool SizeThere(uint32_t frames) { return frames && !(frames % 64) && frames <= 65472; }
System::Sound* SoundOf(K& k, uint32_t port)
{
    const auto it = k.Sys().sounds.find((int)port);
    return it == k.Sys().sounds.end() ? nullptr : &it->second;
}
uint32_t OpenSound(K& k, C& c)
{
    const uint32_t type = c.r[0];
    if (type > 2) return kSoundType;
    if (!SizeThere(c.r[1])) return kSoundSize;
    if (!RateThere((int)c.r[2], type == 0)) return kSoundRate;
    if (c.r[3] > 1) return kSoundFormat;
    int port = 1;
    while (k.Sys().sounds.count(port)) port++;
    if (port > 8) return kSoundFull;
    System::Sound s;
    s.type = (int)type;
    s.frames = c.r[1];
    s.rate = (int)c.r[2];
    s.channels = (int)c.r[3] + 1;
    k.Sys().sounds[port] = s;
    return (uint32_t)port;
}
uint32_t CloseSound(K& k, C& c) { return k.Sys().sounds.erase((int)c.r[0]) ? 0 : kSoundPort; }
uint32_t ConfigSound(K& k, C& c)
{
    System::Sound* s = SoundOf(k, c.r[0]);
    if (!s) return kSoundPort;
    // -1: as it was. All or nothing
    const bool frames = (int)c.r[1] >= 0, rate = (int)c.r[2] >= 0, mode = (int)c.r[3] >= 0;
    if (frames && !SizeThere(c.r[1])) return kSoundSize;
    if (rate && !RateThere((int)c.r[2], s->type == 0)) return kSoundRate;
    if (mode && (c.r[3] & 0xFF) > 1) return kSoundFormat;
    if (frames) s->frames = c.r[1];
    if (rate) s->rate = (int)c.r[2];
    if (mode) s->channels = (int)(c.r[3] & 0xFF) + 1;
    return 0;
}
uint32_t SoundSetting(K& k, C& c)
{
    const System::Sound* s = SoundOf(k, c.r[0]);
    if (!s) return kSoundPort;
    return c.r[1] == 0 ? s->frames : c.r[1] == 1 ? (uint32_t)s->rate : c.r[1] == 2 ? (uint32_t)s->channels - 1 : kSoundConfig;
}
uint32_t VolumeSound(K& k, C& c)
{
    System::Sound* s = SoundOf(k, c.r[0]);
    if (!s) return kSoundPort;
    int v[2];
    const void* from = k.memory.At(c.r[2], sizeof v);
    if (!from) return kSoundPointer;
    std::memcpy(v, from, sizeof v);
    for (int i = 0; i < 2; i++)
        if (c.r[1] >> i & 1 && (v[i] < 0 || v[i] > kLoudest)) return kSoundVolume;
    for (int i = 0; i < 2; i++)
        if (c.r[1] >> i & 1) s->volume[i] = v[i];
    return 0;
}
uint32_t OutputSound(K& k, C& c)
{
    System::Sound* s = SoundOf(k, c.r[0]);
    if (!s) return kSoundPort;
    const uint64_t now = k.Cycles();
    if (!c.r[1])                                        // no block: until all is through
    {
        if (s->end > now) k.SleepUntil(s->end);
        return 0;
    }
    const void* from = k.memory.At(c.r[1], s->frames * 2 * (uint32_t)s->channels);
    if (!from) return kSoundPointer;
    s->end = std::max(s->end, now);
    const uint64_t begins = s->begins = s->end;         // when this one is heard
    s->end += Length(*s, s->frames);
    if (k.Sys().play) k.Sys().play((int)c.r[0], *s, (const int16_t*)from);
    // Its place in the queue is free when the one before it begins, which is when what lies before that is through
    const uint64_t place = s->lastBegins;
    s->lastBegins = begins;
    if (place > now) k.SleepUntil(place);
    return 0;
}
uint32_t SoundLeft(K& k, C& c)
{
    const System::Sound* s = SoundOf(k, c.r[0]);
    if (!s) return kSoundPort;
    const uint64_t now = k.Cycles();
    return s->end > now ? (uint32_t)((s->end - now) * (uint64_t)s->rate / (K::kCyclesPerUs * 1000000)) : 0;
}

constexpr VitaNamed kDevices[] = {
    {"sceDisplayGetVcount", BeatCount}, {"sceDisplayWaitVblankStart", NextBeat},
    {"sceDisplayWaitVblankStartMulti", BeatsOn},
    {"sceDisplayWaitSetFrameBuf", PictureShown},
    {"sceDisplayWaitSetFrameBufMulti", PictureShownFor}, {"sceDisplayGetRefreshRate", RefreshRate},
    {"sceCtrlPeekBufferPositive", PeekPad<false>}, {"sceCtrlPeekBufferPositive2", PeekPad<false>}, {"sceCtrlPeekBufferNegative", PeekPad<true>},
    {"sceCtrlReadBufferPositive", ReadPad<false>}, {"sceCtrlReadBufferPositive2", ReadPad<false>}, {"sceCtrlReadBufferNegative", ReadPad<true>},
    {"sceCtrlSetSamplingModeExt", SetPadMode}, {"sceCtrlSetSamplingMode", SetPadMode}, {"sceCtrlGetSamplingMode", GetPadMode}, {"sceCtrlGetControllerPortInfo", PadPorts}, {"sceCtrlIsMultiControllerSupported", OnePadOnly},
    {"sceTouchSetSamplingState", SetTouch}, {"sceTouchGetSamplingState", GetTouch}, {"sceTouchEnableTouchForce", TouchForce<true>},
    {"sceTouchDisableTouchForce", TouchForce<false>}, {"sceTouchPeek", PeekTouch}, {"sceTouchRead", ReadTouch}, {"sceTouchGetPanelInfo", TouchPanel},
    {"sceMotionStartSampling", MotionOn}, {"sceMotionStopSampling", MotionOff}, {"sceMotionGetState", MotionState}, {"sceMotionGetSensorState", MotionSensor},
    {"sceMotionGetBasicOrientation", BasicOrientation}, {"sceMotionSetDeadband", SetMotion<0>}, {"sceMotionGetDeadband", GetMotion<0>},
    {"sceMotionSetTiltCorrection", SetMotion<1>}, {"sceMotionGetTiltCorrection", GetMotion<1>}, {"sceMotionSetGyroBiasCorrection", SetMotion<2>}, {"sceMotionGetGyroBiasCorrection", GetMotion<2>},
    {"sceMotionMagnetometerOn", Compass<1>}, {"sceMotionMagnetometerOff", Compass<0>}, {"sceMotionGetMagnetometerState", GetMotion<3>},
    {"sceMotionSetAngleThreshold", SetAngle}, {"sceMotionGetAngleThreshold", GetAngle}, {"sceMotionReset", Nothing},
    {"sceAudioOutOpenPort", OpenSound}, {"sceAudioOutReleasePort", CloseSound}, {"sceAudioOutSetConfig", ConfigSound}, {"sceAudioOutGetConfig", SoundSetting},
    {"sceAudioOutSetVolume", VolumeSound}, {"sceAudioOutOutput", OutputSound}, {"sceAudioOutGetRestSample", SoundLeft},
};
}   // namespace

std::span<const VitaNamed> VitaDevices() { return kDevices; }
}   // namespace vita
