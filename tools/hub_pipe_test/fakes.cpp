// SPDX-License-Identifier: GPL-3.0-or-later
// What runtime/hub_link.cpp uses of the program, for recomparch_hub_pipe_test: nothing plays here. The two things the test is
// about are in main.cpp: FamilyHost_EndGame and FamilyHost_Ending (the game saves and ends) and Family_Pause (which can hang).
#include "config.h"
#include "cpu/cpu.h"
#include "family/family_core.h"
#include "family/family_host.h"
#include "family/screens_host.h"
#include "gx/postprocess.h"
#include "gx/video.h"
#include "input/dsu_client.h"
#include "input/gamepad.h"
#include "input/gc_adapter.h"
#include "input/gc_mapping.h"
#include "input/hotkeys.h"
#include "input/mapping.h"
#include "input/wii_mapping.h"
#include "input/wiimote_real.h"
#include "input/xbox_mapping.h"
#include "ios/usb/figures.h"
#include "motion/camera_gate.h"
#include "platform/window.h"

Config g_config;
VideoConfig g_videoConfig;
bool g_hiddenRun = true;
int g_shaderMode = 0;
bool g_asyncShaders = false;
void Renderer_SamplerResetStub() {}
namespace IOS::HLE
{
void USB_SetPassthroughSettings(const std::string&, bool) {}
}

bool Config_ReadInUse(Config&) { return false; }
void Video_SetFullscreen(bool) {}
void Video_SetWindowSize(int, int) {}
void Video_ToggleFullscreen() {}
void Video_TakeDisplaySettings(const Config&) {}
void PostProcess_OptionsChanged() {}
void Window_ApplyDisplay() {}
uint32_t Timebase_Speed() { return 100; }

const RaFamily* Family_Active() { return nullptr; }
bool Family_Paused() { return false; }
void Family_TogglePause() {}
bool Family_Reset() { return false; }
void Family_ApplySettings() {}
void FamilyHost_SettingsChanged() {}
void FamilyHost_TakeFamilySettings(const std::map<std::string, std::string>&) {}
void ScreensHost_Swap() {}

static ControllerKind s_noController;
const ControllerKind& XboxPad_Kind() { return s_noController; }
const ControllerKind& GcPad_Kind() { return s_noController; }
const ControllerKind& Wiimote_Kind() { return s_noController; }
void Mapping_SetGameProfile(const ControllerKind&, int, const std::string&) {}
void Mapping_ReloadAll() {}
void Gamepad_SetBindings(const std::string (&)[12], const std::string (&)[21]) {}
PadType Gamepad_Type(int) { return {}; }
void Hotkeys_ApplySettings() {}
void Hotkeys_RequestScreenshot() {}
void Hotkeys_ToggleFifoRecording() {}
void Hotkeys_ToggleFastForward() {}
void Hotkeys_FrameAdvance() {}
void DsuClient_Configure(bool, const std::string&) {}
bool GcAdapter_WantedFor(const char*, const int[4]) { return false; }
bool GcAdapter_StartFor(const char*, const int[4]) { return false; }
bool GcAdapter_PortConnected(int, bool*) { return false; }
bool GcAdapter_Open() { return false; }
void WiimoteReal_Scan(bool) {}
std::string WiimoteReal_ScanMessage() { return {}; }
int WiimoteReal_Battery(int) { return -1; }
RealExt WiimoteReal_Extension(int) { return {}; }
std::string Figures_ForLog(const std::string& cmd) { return cmd; }
bool Figures_Command(const std::string&) { return false; }

namespace motion
{
bool CameraGate::IsOn() { return false; }
std::string CameraGate::OnName() { return {}; }
uint32_t CameraGate::Generation() { return 0; }
void CameraGate::TurnOff() {}
}
