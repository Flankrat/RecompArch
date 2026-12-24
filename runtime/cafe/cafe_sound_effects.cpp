// SPDX-License-Identifier: GPL-3.0-or-later
// The effects of the console's sound library (AXFX in snd_user and snduser2: echo, chorus, delay). They are not computed yet:
// the sound is played dry. A game sends part of its sound through an effect and mixes in what comes back, so each effect gives
// back silence; left as it was, that part would be heard twice.
#include <algorithm>
#include <cstring>
#include <format>
#include <string>

#include "cafe_base.h"
#include "cafe_sound.h"

namespace cafe
{
namespace
{
constexpr uint32 kSomeMemory = 0x20, kUsualSamples = 96, kMostChannels = 6;
MEMPTR<void> s_get, s_free;          // how the game wants an effect's memory to be taken: only told back
uint32 GetMemSize() { return kSomeMemory; }
uint32 Init() { return 1; }
void Nothing() {}
uint32 Zero() { return 0; }
void SetHooks(void* get, void* free) { s_get = get; s_free = free; }
void GetHooks(MEMPTR<void>* get, MEMPTR<void>* free) { *get = s_get; *free = s_free; }
struct ChannelInfo { uint32be channels, samples; };
// (three channels of 96 samples: left, right, surround)
void Quiet(MEMPTR<uint32be>* channels)
{
    for (uint32 c = 0; c < 3; c++)
        if (channels[c]) memset(channels[c].GetPtr(), 0, kUsualSamples * 4);
}
void QuietMultiChannel(MEMPTR<uint32be>* channels, void*, const ChannelInfo* info)
{
    for (uint32 c = 0; c < std::min<uint32>(info->channels, kMostChannels); c++)
        if (channels[c]) memset(channels[c].GetPtr(), 0, std::min<uint32>(info->samples, 2 * kUsualSamples) * 4);
}
}

void InitializeSoundEffects()
{
    s_get = s_free = nullptr;
    for (const char* library : { "snd_user", "snduser2" })
    {
        cafeExportRegisterFunc(SetHooks, library, "AXFXSetHooks", 0);
        cafeExportRegisterFunc(GetHooks, library, "AXFXGetHooks", 0);
        cafeExportRegisterFunc(Nothing, library, "AXFX2SetMemAllocFns", 0);
        for (const char* effect : { "Chorus", "ChorusExp", "Delay", "DelayExp", "ReverbHi", "ReverbHiExp", "ReverbStd", "ReverbStdExp", "MultiChReverb", "MultiChChorus", "MultiChDelay" })
        {
            const std::string name = std::string("AXFX") + effect;
            cafeExportRegisterFunc(GetMemSize, library, (name + "GetMemSize").c_str(), 0);
            for (const char* what : { "Init", "Settings", "SettingsUpdate", "SettingsUpdateNoReset" }) cafeExportRegisterFunc(Init, library, (name + what).c_str(), 0);
            cafeExportRegisterFunc(Nothing, library, (name + "Shutdown").c_str(), 0);
            if (name.starts_with("AXFXMultiCh")) cafeExportRegisterFunc(QuietMultiChannel, library, (name + "Callback").c_str(), 0);
            else cafeExportRegisterFunc(Quiet, library, (name + "Callback").c_str(), 0);
        }
        cafeExportRegisterFunc(Nothing, library, "MIXQuit", 0);
    }
    // AX functions that only set something about sound that isn't made here: the speakers of Wii Remotes, the surround sound for
    // the GamePad's two speakers (DRCVS), a compressor, how voices are ranked when there are too many. And measuring: nothing measured.
    for (const char* library : { "snd_core", "sndcore2" })
        for (const char* name : { "AXSetDRCVSMode", "AXSetDRCVSLC", "AXSetDRCVSSpeakerPosition", "AXSetDRCVSSurroundDepth", "AXSetDRCVSDownmixBalance", "AXSetDRCVSSurroundLevelGain",
                                  "AXSetDRCVSOutputGain", "AXSetDRCVSLimiter", "AXSetDRCVSLimiterThreshold", "AXSetDeviceCompressor", "AXSetDeviceLinearUpsampler", "AXSetVoiceRmtOn",
                                  "AXSetVoiceRmtIIR", "AXSetVoiceRmtIIRCoefs", "AXRmtGetSamplesLeft", "AXRmtGetSamples", "AXRmtAdvancePtr", "AXSetVoicePriority", "AXInitProfile",
                                  "AXGetSwapProfile", "AXPrepareEfxData", "AXSetMaxVoices", "AXSetDspLoadLimit", "AXSetPpcLoadLimit", "AXGetDspCycles" })
            cafeExportRegisterFunc(Zero, library, name, 0);
}
}
