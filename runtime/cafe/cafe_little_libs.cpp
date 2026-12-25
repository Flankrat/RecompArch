// SPDX-License-Identifier: GPL-3.0-or-later
// Small system functions a program calls on its way: Wii Remotes and Pro Controllers (padscore: none is there; players use the
// GamePad), a keyboard (nsyskbd: none), the copying machine (dmae), the console's own settings (MCP, UC), back to the menu.
// Written new; names and layouts from wut's headers, dmae's answers as Cemu has them (dmae.cpp).
#include <algorithm>
#include <cstring>

#include "cafe_life.h"

#include "coreinit/coreinit_Thread.h"
#include "coreinit/coreinit_Time.h"

namespace coreinit { void DCFlushRange(MPTR addr, uint32 size); }      // (coreinit_Memory.cpp)

namespace cafe
{
namespace
{
// -- padscore
constexpr sint32 kNoController = -1, kNoSuchChannel = -2;      // (WPAD_ERROR_NO_CONTROLLER, KPAD_ERROR_INVALID_CONTROLLER)
void Nothing() {}
sint32 WPADProbe(uint32, uint32be* extension)
{
    if (extension) *extension = 0xFD;        // (WPAD_EXT_DEV_NOT_FOUND)
    return kNoController;
}
sint32 NoSuchController() { return kNoController; }
uint32 WPADGetStatus() { return 1; }         // of the library, not of a controller: ready (as in Cemu). Star Fox Zero asks until it is
sint32 KPADRead(uint32, void*, uint32) { return 0; }
sint32 KPADReadEx(uint32, void*, uint32, uint32be* error)
{
    if (error) *error = (uint32)kNoSuchChannel;
    return 0;
}
// (setting a function to be called when one is connected gives back the one before: none)
uint32 NoFunction(uint32, uint32) { return 0; }
uint32 KPADGetMaxControllers() { return 4; }
sint32 KPADSetMaxControllers(uint32) { return 0; }
sint32 KPADFine() { return 0; }
// (asked for such a setting: nothing is corrected, everything is 0. Parameters as in wut's headers)
void OneSetting(uint32, uint32be* value) { *value = 0; }
void TwoSettings(uint32, uint32be* first, uint32be* second) { *first = *second = 0; }
void NotCorrected(PPCContext& __restrict cpu, uint8_t* __restrict) { cpu.f[1] = {}; ChargeCall(cpu); }       // (its answer is a float)
sint32 LcdMode(uint32, uint32be* mode) { *mode = 0; return 0; }
struct TouchCalibration { uint16be x, y; float32be wide, high; };
void VPADGetTPCalibrationParam(uint32, TouchCalibration* out)       // (as the console's own menu leaves it, says Cemu)
{
    out->x = 92;
    out->y = 254;
    out->wide = 1280.0f / 3883.0f;
    out->high = 720.0f / 3694.0f;
}
sint32 AXGetDRCVSMode(uint32be* mode) { if (mode) *mode = 0; return 0; }
sint32 NoKeyboard() { return 1; }

// -- nsyskbd: 0 is fine
sint32 KBDFine() { return 0; }

// -- dmae: copies are done when the function returns
uint64 s_done;
uint64 Copied(void* to, uint32 words)
{
    if (words) coreinit::DCFlushRange(MEMPTR<void>(to).GetMPTR(), words * 4);          // (the graphics learn of it)
    return s_done = coreinit::OSGetSystemTime();
}
uint64 DMAECopyMem(uint8* out, const uint8* in, uint32 words, uint32 swapped)
{
    const size_t size = (size_t)words * 4, unit = swapped <= 3 ? (size_t)1 << swapped : 1;      // (swapped: 0, 1, 2, 3: units of 1, 2, 4, 8 bytes)
    if (unit == 1) memmove(out, in, size);
    else
        for (size_t at = 0; at + unit <= size; at += unit)
        {
            uint8 one[8];
            memcpy(one, in + at, unit);
            std::reverse_copy(one, one + unit, out + at);
        }
    return Copied(out, words);
}
uint64 DMAEFillMem(uint32be* out, uint32 value, uint32 words)
{
    for (uint32 i = 0; i < words; i++) out[i] = value;
    return Copied(out, words);
}
uint32 DMAEWaitDone() { return 1; }          // (its parameter, a time: any is over)
uint64 DMAEGetTimeStamp() { return s_done; }

// -- the console itself: sold in America, set to English
constexpr uint32 kAmerica = 2, kEnglish = 1, kUnitedStates = 49;
constexpr sint32 kHandle = 1, kKeyNotFound = -0x200009;
sint32 OpenSettings() { return kHandle; }
sint32 CloseSettings(sint32) { return 0; }
sint32 MCP_GetSysProdSettings(sint32, uint8* settings)
{
    constexpr uint32 kSize = 0x46, kProductArea = 0, kGameRegion = 8;
    memset(settings, 0, kSize);
    *(uint32be*)(settings + kProductArea) = kAmerica;
    *(uint32be*)(settings + kGameRegion) = kAmerica;
    return 0;
}
struct SystemSetting
{
    /* +0x00 */ char name[64];
    /* +0x40 */ uint32be access, type, error, size;
    /* +0x50 */ MEMPTR<uint8> data;
};
static_assert(sizeof(SystemSetting) == 0x54);
sint32 UCReadSysConfig(sint32, uint32 count, SystemSetting* settings)
{
    static const struct { const char* name; uint32 value; } kKnown[] = {
        { "cafe.language", kEnglish }, { "cafe.cntry_reg", kUnitedStates }, { "cafe.eula_version", 0 }, { "cafe.eula_agree", 0 },
        { "cafe.eco", 0 }, { "cafe.fast_boot", 0 }, { "cafe.initial_launch", 2 }, { "parent.enable", 0 },
    };
    sint32 result = 0;
    for (SystemSetting* one = settings; one != settings + count; one++)
    {
        const auto known = std::find_if(std::begin(kKnown), std::end(kKnown), [&](const auto& k) { return !strncmp(k.name, one->name, sizeof one->name); });
        if (known == std::end(kKnown))
        {
            one->error = (uint32)kKeyNotFound;
            result = kKeyNotFound;
            continue;
        }
        one->error = 0;
        if (!one->data) continue;
        // (as wide as the program has room for, in the console's byte order)
        for (uint32 i = 0, size = std::min<uint32>(one->size, 4); i < size; i++) one->data[i] = (uint8)(known->value >> 8 * (size - 1 - i));
    }
    return result;
}

// -- the console switching itself off or dimming its picture when nobody plays: never (the PC does that)
bool s_dims;
sint32 IMDimOn() { s_dims = true; return 0; }
sint32 IMDimOff() { s_dims = false; return 0; }
sint32 IMIsDimEnabled(uint32be* on) { *on = s_dims; return 0; }
sint32 IMIsAPDEnabledBySysSettings(uint32be* on) { *on = 0; return 0; }
sint32 IMHalfAnHour(uint32be* seconds) { *seconds = 30 * 60; return 0; }
sint32 IMGetAPDPeriod(uint32be* seconds) { *seconds = 600; return 0; }
sint32 IM_GetParameter(sint32, uint32, uint32 which, uint32be* out) { *out = which ? 0 : 600; return 0; }
// (the machine: one as sold)
uint32 bspGetHardwareVersion(uint32be* version) { *version = 0x11000000; return 0; }

// -- there is no menu to go back to: the program is told to leave, as it would be on the console
// The numbers of the console's own programs, as sold in America (Cemu's sysapp.cpp); games look for some of their files
uint64 _SYSGetSystemApplicationTitleId(uint32 which)
{
    static constexpr uint32 kLow[] = { 0x10040100, 0x10047100, 0x10048100, 0x10049100, 0x1004A100, 0x1004B100, 0x1004C100, 0x1004D100, 0x1004E100, 0x10059100, 0x1005A100, 0x10062100 };
    constexpr uint32 kManual = 9;            // (of another kind than the rest)
    return which < std::size(kLow) ? (uint64)(which == kManual ? 0x0005001B : 0x00050010) << 32 | kLow[which] : 0;
}
// What another of the console's programs handed over when it started this one: nothing did (its kind, the second one: 0, none)
sint32 SYSGetArguments(void*, uint32be* kind) { if (kind) *kind = 0; return 0; }
uint32 SYSLaunchMenu() { AskToLeave(); return 0; }
void _Exit(sint32 code) { GameLeft(code); }
sint32 FSUnmount(void*, void*, const char*, uint32) { return 0; }      // (the SD card stays where it is)

// -- gx2: how the GamePad's picture is made (one, once per picture); lines are one pixel wide, as in Cemu
uint32 GX2GetSystemDRCScanMode() { return 1; }
void GX2SetLineWidth(float) {}
}

void InitializeLittleLibs()
{
    s_done = 0;
    for (const char* name : { "KPADInit", "KPADInitEx", "KPADShutdown", "WPADInit", "WPADShutdown", "WPADEnableURCC", "WPADEnableWiiRemote", "WPADDisconnect",
                              "WPADControlMotor", "KPADEnableDPD", "KPADDisableDPD", "WPADSetAutoSleepTime" })
        cafeExportRegisterFunc(Nothing, "padscore", name, 0);
    for (const char* name : { "WPADSetConnectCallback", "WPADSetExtensionCallback", "KPADSetConnectCallback", "KPADSetSamplingCallback", "WPADSetSamplingCallback" })
        cafeExportRegisterFunc(NoFunction, "padscore", name, 0);
    cafeExportRegister("padscore", WPADProbe, 0);
    cafeExportRegister("padscore", KPADRead, 0);
    cafeExportRegister("padscore", KPADReadEx, 0);
    cafeExportRegister("padscore", KPADGetMaxControllers, 0);
    cafeExportRegister("padscore", KPADSetMaxControllers, 0);
    cafeExportRegister("padscore", WPADGetStatus, 0);

    // settings of controllers that aren't there, and of the GamePad's motion: it lies still
    for (const char* name : { "KPADSetBtnRepeat", "KPADGetMplsWorkSize", "KPADReset", "KPADSetAccParam", "KPADSetDistParam", "KPADSetHoriParam",
                              "KPADSetMplsWorkarea", "KPADSetPosParam", "KPADEnableStickCrossClamp", "KPADSetControlDpdCallback",
                              "KPADSetControlMplsCallback", "WPADRegisterAllocator", "KPADDisableMpls", "KPADEnableMpls",
                              "WPADResetAutoSleepTimeCount", "KPADDisableMplsAccRevise", "KPADDisableMplsDirRevise", "KPADDisableMplsDpdRevise",
                              "KPADDisableMplsZeroPlay", "KPADEnableMplsAccRevise", "KPADEnableMplsDirRevise", "KPADEnableMplsDpdRevise",
                              "KPADEnableMplsZeroPlay", "KPADInitMplsZeroDriftMode", "KPADResetMpls", "KPADSetAccPlayMode", "KPADSetFSStickClamp",
                              "KPADSetMplsAccReviseParam", "KPADSetMplsDirReviseBase", "KPADSetMplsDirReviseParam", "KPADSetMplsDpdReviseParam",
                              "KPADSetMplsZeroDriftMode", "KPADSetMplsZeroPlayParam", "KPADStartMplsCalibration", "KPADWorkMplsCalibration",
                              "WPADDisableBluetooth", "WPADSetSensorBar" })
        cafeExportRegisterFunc(KPADFine, "padscore", name, 0);
    for (const char* name : { "VPADSetBtnRepeat", "VPADSetAccParam",
                              "VPADEnableGyroZeroPlay", "VPADSetGyroZeroPlayParam",
                              "VPADSetStickOrigin", "VPADDisableGyroAccRevise", "VPADDisableGyroDirRevise", "VPADDisableGyroZeroPlay",
                              "VPADEnableGyroAccRevise", "VPADEnableGyroDirRevise", "VPADInitGyroAccReviseParam", "VPADInitGyroDirReviseParam",
                              "VPADInitGyroZeroDriftMode", "VPADSetAccPlayMode", "VPADSetGyroAccReviseParam", "VPADSetGyroDirReviseParam",
                              "VPADSetGyroDirection", "VPADSetGyroZeroDriftMode", "VPADEnableStickCrossClamp", "VPADInitGyroZeroPlayParam",
                              "VPADSetButtonProcMode", "VPADSetGyroDirReviseBase", "VPADSetGyroDirectionMag", "VPADSetSensorBar",
                              "VPADSetTPCalibrationParam" })
        cafeExportRegisterFunc(KPADFine, "vpad", name, 0);
    for (const char* name : { "WPADControlSpeaker", "WPADGetSpeakerVolume", "WPADCanSendStreamData", "WPADSendStreamData",
                              "WPADIsDpdEnabled", "WPADIsMotorEnabled", "WPADIsMplsAttached", "WPADGetBatteryLevel", "WPADGetInfoAsync", "WPADRead" })
        cafeExportRegisterFunc(NoSuchController, "padscore", name, 0);

    for (const char* name : { "VPADGetGyroDirReviseParam", "VPADGetGyroZeroDriftMode", "VPADGetGyroZeroPlayParam" }) cafeExportRegisterFunc(OneSetting, "vpad", name, 0);
    for (const char* name : { "VPADGetAccParam", "VPADGetGyroAccReviseParam" }) cafeExportRegisterFunc(TwoSettings, "vpad", name, 0);
    for (const char* name : { "KPADGetMplsDirReviseParam", "KPADGetMplsDpdReviseParam", "KPADGetMplsZeroDriftMode", "KPADGetMplsZeroPlayParam" }) cafeExportRegisterFunc(OneSetting, "padscore", name, 0);
    cafeExportRegisterFunc(TwoSettings, "padscore", "KPADGetMplsAccReviseParam", 0);
    for (const char* name : { "VPADIsEnableGyroAccRevise", "VPADIsEnableGyroDirRevise", "VPADIsEnableGyroZeroDrift", "VPADIsEnableGyroZeroPlay" }) AddExport("vpad", name, NotCorrected);
    for (const char* name : { "KPADIsEnableMplsAccRevise", "KPADIsEnableMplsDirRevise", "KPADIsEnableMplsDpdRevise", "KPADIsEnableMplsZeroDrift", "KPADIsEnableMplsZeroPlay" })
        AddExport("padscore", name, NotCorrected);
    cafeExportRegisterFunc(LcdMode, "vpad", "VPADGetLcdMode", 0);
    cafeExportRegisterFunc(KPADFine, "vpad", "VPADGetAccPlayMode", 0);
    cafeExportRegister("vpad", VPADGetTPCalibrationParam, 0);
    for (const char* library : { "snd_core", "sndcore2" }) cafeExportRegister(library, AXGetDRCVSMode, 0);        // (the others: cafe_sound_effects.cpp)
    for (const char* name : { "KBDGetChannelStatus", "KBDGetModState" }) cafeExportRegisterFunc(NoKeyboard, "nsyskbd", name, 0);

    for (const char* name : { "KBDInit", "KBDSetup", "KBDTeardown", "KBDSetCountry" }) cafeExportRegisterFunc(KBDFine, "nsyskbd", name, 0);

    cafeExportRegister("dmae", DMAECopyMem, 0);
    cafeExportRegister("dmae", DMAEFillMem, 0);
    cafeExportRegister("dmae", DMAEWaitDone, 0);
    cafeExportRegisterFunc(DMAEGetTimeStamp, "dmae", "DMAEGetRetiredTimeStamp", 0);
    cafeExportRegisterFunc(DMAEGetTimeStamp, "dmae", "DMAEGetLastSubmittedTimeStamp", 0);

    cafeExportRegisterFunc(OpenSettings, "coreinit", "MCP_Open", 0);
    cafeExportRegisterFunc(CloseSettings, "coreinit", "MCP_Close", 0);
    cafeExportRegister("coreinit", MCP_GetSysProdSettings, 0);
    cafeExportRegisterFunc(OpenSettings, "coreinit", "UCOpen", 0);
    cafeExportRegisterFunc(CloseSettings, "coreinit", "UCClose", 0);
    cafeExportRegister("coreinit", UCReadSysConfig, 0);
    cafeExportRegister("coreinit", FSUnmount, 0);
    s_dims = true;
    cafeExportRegisterFunc(IMDimOn, "coreinit", "IMEnableDim", 0);
    cafeExportRegisterFunc(IMDimOff, "coreinit", "IMDisableDim", 0);
    cafeExportRegister("coreinit", IMIsDimEnabled, 0);
    cafeExportRegister("coreinit", IMIsAPDEnabledBySysSettings, 0);
    cafeExportRegisterFunc(IMHalfAnHour, "coreinit", "IMGetTimeBeforeAPD", 0);
    cafeExportRegisterFunc(IMHalfAnHour, "coreinit", "IMGetTimeBeforeDimming", 0);
    cafeExportRegister("coreinit", IMGetAPDPeriod, 0);
    cafeExportRegister("coreinit", IM_GetParameter, 0);
    cafeExportRegister("coreinit", bspGetHardwareVersion, 0);
    // what changes nothing here, or finds nothing: an SD card pulled out, orders of writes to devices, drivers, single registers
    for (const char* name : { "FSSetStateChangeNotification", "OSEnforceInorderIO", "OSCoherencyBarrier", "OSReadRegister16", "OSWriteRegister16", "__OSReadRegister32Ex", "__OSWriteRegister32Ex",
                              "OSDriver_Register", "OSDriver_Deregister", "OSSetScreenCapturePermission", "OSBlockThreadsOnExit", "ENVGetEnvironmentVariable", "FSSetCmdPriority" })
        cafeExportRegisterFunc(KBDFine, "coreinit", name, 0);
    // and gx2's edges by transparency, tessellation (not used without its shaders) and the depth buffer's shortcuts
    for (const char* name : { "GX2InitDepthBufferHiZEnable", "GX2SetMaxTessellationLevel", "GX2SetMinTessellationLevel" }) cafeExportRegisterFunc(KBDFine, "gx2", name, 0);
    cafeExportRegisterFunc(_Exit, "coreinit", "_Exit", 0);
    cafeExportRegister("sysapp", SYSLaunchMenu, 0);
    cafeExportRegister("sysapp", SYSGetArguments, 0);
    cafeExportRegister("sysapp", _SYSGetSystemApplicationTitleId, 0);
    cafeExportRegister("gx2", GX2GetSystemDRCScanMode, 0);
    cafeExportRegister("gx2", GX2SetLineWidth, 0);
}
}
