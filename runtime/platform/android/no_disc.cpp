// SPDX-License-Identifier: GPL-3.0-or-later
// Disc images on Android: not yet. The installer (install/install.cpp, wii_key.cpp) reads them
// with nod, a Rust library built for Windows and Linux x86-64 only so far; until it is built for
// Android (arm64), games are installed elsewhere and copied over, and these answer "no".
#include "../../install/install.h"
#include "../../install/wii_key.h"

namespace
{
const char* kNoDisc = "Installing from a disc image isn't supported on Android yet";
}

const wchar_t* const kInstallImageFilter = L"";

std::string Install_GameId(const std::filesystem::path&) { return {}; }
std::string Install_GameTitle(const std::filesystem::path&) { return {}; }
std::string Install_OpenError(const std::filesystem::path&) { return "this build has no disc reader"; }
bool Install_ReadDiscFile(const std::filesystem::path&, const std::string&, std::vector<uint8_t>&, size_t) { return false; }
InstallResult Install_Run(const std::filesystem::path&, const std::filesystem::path&, InstallProgress&, std::string& error, bool,
                          std::filesystem::path*)
{
    error = kNoDisc;
    return InstallResult::OpenFailed;
}
std::filesystem::path Install_SourceImage(const std::filesystem::path&) { return {}; }
bool Install_RaHash(const std::filesystem::path&, std::string&, std::string& error)
{
    error = kNoDisc;
    return false;
}
bool Install_SetSourceImage(const std::filesystem::path&, const std::filesystem::path&) { return false; }
bool Install_ReadIso(const std::filesystem::path&, std::vector<uint8_t>&, std::string& error, std::atomic<bool>*,
                     bool* outOfMemory)
{
    if (outOfMemory) *outOfMemory = false;   // no reader at all, which is not a lack of memory
    error = kNoDisc;
    return false;
}
bool Install_ReadIsoInto(const std::filesystem::path&, uint8_t*, uint64_t, std::string& error, std::atomic<bool>*)
{
    error = kNoDisc;
    return false;
}
uint64_t Install_DiscSize(const std::filesystem::path&) { return 0; }
bool Install_IsPlainIso(const std::filesystem::path&) { return false; }
bool Install_DiffIso(const uint8_t*, uint64_t, const std::filesystem::path&, const std::filesystem::path&, std::vector<std::string>&,
                     std::string& error, std::atomic<bool>*)
{
    error = kNoDisc;
    return false;
}

bool WiiKey_Parse(const std::string&, uint8_t[16]) { return false; }
bool WiiKey_ParseFile(const std::filesystem::path&, uint8_t[16]) { return false; }
bool WiiKey_Check(const uint8_t[16]) { return false; }
std::filesystem::path WiiKey_Path() { return {}; }
bool WiiKey_Have() { return false; }
bool WiiKey_Save(const uint8_t[16], std::string& error)
{
    error = kNoDisc;
    return false;
}
void WiiKey_Apply() {}
bool WiiKey_IsMissingError(const std::string&) { return false; }
