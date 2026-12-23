// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: what the rest of PPSSPP calls in the parts that are not built here. A game that asks for one
// of these libraries is told that it doesn't exist, as for any library PPSSPP doesn't know.
#include "Core/HLE/sceMpeg.h"
#include "Core/HLE/scePsmf.h"
#include "Core/HLE/sceMp4.h"
#include "Core/HLE/sceAac.h"
#include "Common/GPU/Vulkan/VulkanLoader.h"
#include "Core/Core.h"
#include "Core/Reporting.h"

// films
void __MpegInit() {}
void __MpegDoState(PointerWrap &) {}
void __MpegShutdown() {}
void __MpegLoadModule(int, u32) {}
void Register_sceMpeg() {}
void Register_sceMpegbase() {}
void __VideoPmpInit() {}
void __VideoPmpDoState(PointerWrap &) {}
void __VideoPmpShutdown() {}
void MpegSetPmpVideoSource(u32, int) {}
void Register_scePsmf() {}
void Register_scePsmfPlayer() {}
void __PsmfInit() {}
void __PsmfPlayerLoadModule(int, u32) {}
void __PsmfDoState(PointerWrap &) {}
void __PsmfPlayerDoState(PointerWrap &) {}
void __PsmfShutdown() {}
void Register_sceMp4() {}
void Register_mp4msv() {}
void Register_sceAac() {}
void __AACShutdown() {}
void __AACDoState(PointerWrap &) {}

// PPSSPP's reports to its own server: never sent
namespace Reporting {
void Init() {}
void Shutdown() {}
void DoState(PointerWrap &) {}
void UpdateConfig() {}
void NotifyDebugger() {}
void NotifyExecModule(const char *, int, uint32_t) {}
bool IsEnabled() { return false; }
bool IsSupported() { return false; }
bool Enable(bool, const std::string &) { return false; }
void EnableDefault() {}
void ReportMessage(const char *, ...) {}
void ReportMessageFormatted(const char *, const char *) {}
bool ShouldLogNTimes(const char *, int) { return false; }
void ResetCounts() {}
void QueueCRC(const Path &) {}
bool HasCRC(const Path &) { return false; }
void CancelCRC() {}
uint32_t RetrieveCRC(const Path &) { return 0; }
}

// ---- the network: comes with multiplayer (stage P7). A game sees a PSP whose wireless switch is off.
#include "Common/VR/PPSSPPVR.h"
#include "Core/AVIDump.h"
#include "Core/Debugger/WebSocket.h"
#include "Core/HLE/proAdhoc.h"
#include "Core/HLE/sceNet.h"
#include "Core/HLE/sceNetAdhoc.h"
#include "Core/HLE/sceNetAdhocMatching.h"
#include "Core/HLE/sceNetInet.h"
#include "Core/HLE/sceNetResolver.h"
#include "Core/HLE/sceNet_lib.h"
#include "Core/HLE/sceNp.h"
#include "Core/Util/GameDB.h"
#include "Core/WaveFile.h"

bool g_netInited, g_netApctlInited, netAdhocctlInited;
u32 netApctlState;
SceNetApctlInfoInternal netApctlInfo;
extern const char *const defaultNetConfigName = "";
extern const char *const defaultNetSSID = "";
int npSigninState;
PSPTimeval npSigninTimestamp;
void Register_sceNet() {}
void Register_sceNetApctl() {}
void Register_sceNetApctl_lib() {}
void Register_sceWlanDrv() {}
void Register_sceNetUpnp() {}
void Register_sceNetIfhandle() {}
void Register_sceNetIfhandle_lib() {}
void Register_sceIdStorage_driver() {}
void Register_sceNetInet() {}
void Register_sceNetResolver() {}
void Register_sceNet_lib() {}
void Register_sceNetAdhoc() {}
void Register_sceNetAdhocDiscover() {}
void Register_sceNetAdhocMatching() {}
void Register_sceNetAdhocctl() {}
void Register_sceNetAdhocctl_lib() {}
void Register_sceNp() {}
void Register_sceNpService() {}
void Register_sceNpAuth() {}
void Register_sceNpCommerce2() {}
void __NpInit() {}
void __NetInit() {}
void __NetShutdown() {}
void __NetDoState(PointerWrap &) {}
void __NetAdhocInit() {}
void __NetAdhocShutdown() {}
void __NetAdhocDoState(PointerWrap &) {}
bool __NetAdhocConnected() { return false; }
bool __NetAdhocInGroup() { return false; }
void __NetAdhocMatchingInit() {}
void __NetAdhocMatchingShutdown() {}
int NetApctl_GetState() { return 0; }
int NetAdhocctl_GetState() { return 0; }
int sceNetApctlConnect(int) { return -1; }
int sceNetApctlDisconnect() { return -1; }
int sceNetAdhocctlCreate(const char *) { return -1; }
int sceNetAdhocctlConnect(const char *) { return -1; }
int sceNetAdhocctlJoin(u32) { return -1; }
int sceNetAdhocctlScan() { return -1; }
int sceNetAdhocctlGetScanInfo(u32, u32) { return -1; }
void getLocalMac(SceNetEtherAddr *) {}
void StartInfraJsonDownload() {}
bool PollInfraJsonDownload(std::string *) { return false; }
bool LoadAutoDNS(std::string_view) { return false; }
void DeleteAutoDNSCacheFile() {}
bool NetworkWarnUserIfOnlineAndCantSavestate() { return false; }
bool NetworkWarnUserIfOnlineAndCantSpeed() { return false; }
bool NetworkAllowSaveState() { return true; }
bool NetworkAllowSpeedControl() { return true; }

// ---- PPSSPP's own tools around the game
void WebSocketDebuggerTick() {}
bool WebSocketDebuggerHasClients() { return false; }
bool AVIDump::Start(int, int) { return false; }
void AVIDump::Stop() {}
WaveFileWriter::WaveFileWriter() {}
WaveFileWriter::~WaveFileWriter() {}
bool WaveFileWriter::Start(const Path &, unsigned int) { return false; }
void WaveFileWriter::Stop() {}
void WaveFileWriter::AddStereoSamples(const short *, uint32_t) {}
GameDB g_gameDB;
bool GameDB::GetGameInfos(std::string_view, std::vector<GameDBInfo> *) { return false; }
extern const char *PPSSPP_GIT_VERSION;
const char *PPSSPP_GIT_VERSION = "06d5847 (RecompArch)";

// ---- virtual reality headsets
bool IsVREnabled() { return false; }
void SetVRCompat(VRCompatFlag, long) {}
bool IsBigScreenVRMode() { return false; }
bool IsFlatVRGame() { return false; }
bool IsFlatVRScene() { return false; }
bool IsGameVRScene() { return false; }
bool IsImmersiveVRMode() { return false; }
bool IsProjection2D(const float *) { return false; }
bool Is2DVRObject(float *, bool) { return false; }
float GetWorldUnitsPerMeter() { return 1.0f; }
void UpdateVRParams(float *) {}
void UpdateVRProjection(float *, float *) {}
void UpdateVRView(float *, float *) {}

#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/GPU/ShaderTranslation.h"
#include "Common/GPU/Vulkan/VulkanLoader.h"
#include "Common/Net/HTTPRequest.h"
#include "Core/FileLoaders/HTTPFileLoader.h"
GLExtensions gl_extensions;
bool VulkanMayBeAvailable() { return false; }
bool TranslateShader(std::string *, ShaderLanguage, const ShaderLanguageDesc &, TranslatedShaderMetadata *, std::string, ShaderLanguage, ShaderStage, std::string *) { return false; }
namespace http {
std::shared_ptr<Request> RequestManager::StartDownload(std::string_view, const Path &, RequestFlags, const char *, std::string_view, RequestCompletionCallback) { return nullptr; }
void RequestManager::CancelAll() {}
void RequestManager::Update() {}
}
#ifdef _WIN32
// PPSSPP can list code of every processor on Windows, for its debugger
#include "Common/Arm64Emitter.h"
#include "ext/disarm.h"
#include "ext/loongarch-disasm.h"
#include "ext/riscv-disas.h"
const char *ArmRegName(int) { return ""; }
void ArmDis(unsigned int, unsigned int, char *output, int size, bool) { if (size > 0) *output = 0; }
void riscv_inst_fetch(const uint8_t *, rv_inst *instruction, size_t *length) { *instruction = 0; *length = 4; }
void riscv_disasm_inst(char *output, size_t size, rv_isa, uint64_t, rv_inst) { if (size) *output = 0; }
void la_disasm(uint32_t, Ins *) {}
void sprint_ins(Ins *, char *output) { *output = 0; }
namespace Arm64Gen { float FPImm8ToFloat(uint8_t) { return 0.0f; } }
#endif
