// SPDX-License-Identifier: GPL-2.0-or-later
// recomparch_mods_ui_test: the stand-ins declared in stand_ins.h, and the Dear ImGui test-engine
// hooks that list the items of each frame. Nothing here reads a disc, the network or the real
// mods folder; only Http_Download writes a one-byte file where the tab asks for it, so the tab's
// clean-up of its download folder can be checked.
#include "stand_ins.h"

#include "log.h"
#include "cpu/game_dll.h"
#include "mods/image_patch.h"
#include "net/http.h"
#include "platform/md5.h"
#include "platform/platform.h"
#include "platform/ui.h"
#include "ui/achievements_ui.h"
#include "ui/gecko_ui.h"
#include "ui/settings_ui.h"
#include "ui/ui_image.h"

#include <chrono>
#include <fstream>
#include <new>
#include <stdexcept>
#include <thread>

namespace fs = std::filesystem;

StandIns g_standIns;
Config g_config;

namespace
{
// A worker held by a test waits here until the test lets it go on.
void WaitWhileHeld(const std::atomic<bool>& hold)
{
    while (hold && !g_standIns.releaseHeld) std::this_thread::sleep_for(std::chrono::milliseconds(1));
}
}  // namespace

// ---------------------------------------------------------------- mods folder

std::vector<fs::path> Mods_Roots(const std::string& configuredDir)
{
    return { fs::path(configuredDir) };
}

fs::path Mods_MainDir(const std::string& configuredDir)
{
    return fs::path(configuredDir);
}

// Saved settings first, in their order and with their switches; folders without a setting
// follow, switched on.
std::vector<ModInfo> Mods_Scan(const std::vector<fs::path>&, const std::vector<ModSetting>& settings, const std::string&)
{
    ++g_standIns.scanCount;
    std::vector<ModInfo> found;
    for (const ModSetting& setting : settings)
        for (const ModInfo& onDisk : g_standIns.modsOnDisk)
            if (onDisk.folder == setting.folder)
            {
                found.push_back(onDisk);
                found.back().enabled = setting.enabled;
            }
    for (const ModInfo& onDisk : g_standIns.modsOnDisk)
    {
        bool hasSetting = false;
        for (const ModSetting& setting : settings) hasSetting = hasSetting || setting.folder == onDisk.folder;
        if (!hasSetting)
        {
            found.push_back(onDisk);
            found.back().enabled = true;
        }
    }
    return found;
}

std::vector<ModSetting> Mods_Settings(const std::vector<ModInfo>& mods)
{
    std::vector<ModSetting> settings;
    for (const ModInfo& modEntry : mods) settings.push_back(ModSetting{ modEntry.folder, modEntry.enabled });
    return settings;
}

// Follows the rule of the real one (mods.h): with two or more variant folders, the first gets a
// setting (on) unless one exists already, which then keeps its place and switch; every other variant
// loses any setting it had and is listed again at the end, off. Folder names compare as they are
// (the real one ignores case; the checks use exact names).
void Mods_PlaceInstalledVariants(std::vector<ModSetting>& settings, const std::vector<std::string>& variantFolders)
{
    if (variantFolders.size() < 2) return;
    bool firstListed = false;
    for (const ModSetting& setting : settings) firstListed = firstListed || setting.folder == variantFolders[0];
    if (!firstListed) settings.push_back(ModSetting{ variantFolders[0], true });
    for (size_t index = 1; index < variantFolders.size(); ++index)
    {
        std::vector<ModSetting> kept;
        for (const ModSetting& setting : settings)
            if (setting.folder != variantFolders[index]) kept.push_back(setting);
        kept.push_back(ModSetting{ variantFolders[index], false });
        settings = std::move(kept);
    }
}

const std::vector<ModInfo>& Mods_Loaded()
{
    return g_standIns.loadedMods;
}

std::vector<InstalledMod> ModInstall_Records(const fs::path&)
{
    return g_standIns.installRecords;
}

CodeModInfo CodeMods_Scan(const fs::path& modDir)
{
    const auto found = g_standIns.codeByFolder.find(modDir.filename().string());
    return found == g_standIns.codeByFolder.end() ? CodeModInfo{} : found->second;
}

CodeModBuild CodeMods_BuildState(const std::string& folder, const CodeModInfo&)
{
    const auto found = g_standIns.buildStateByFolder.find(folder);
    return found == g_standIns.buildStateByFolder.end() ? CodeModBuild::Missing : found->second;
}

// "profile" followed by "-<folder>.<fingerprint>" for each code mod, in order.
std::string CodeMods_ProfileIdOf(const std::vector<std::pair<std::string, std::string>>& folderFingerprints)
{
    std::string profile = "profile";
    for (const auto& [folder, fingerprint] : folderFingerprints) profile += "-" + folder + "." + fingerprint;
    return profile;
}

// ---------------------------------------------------------------- GameBanana

bool Gb_FetchList(std::vector<GbMod>& out, std::string& error)
{
    ++g_standIns.listFetchCount;
    WaitWhileHeld(g_standIns.holdListFetch);
    if (!g_standIns.listFetchWorks)
    {
        error = "net down";
        return false;
    }
    std::lock_guard<std::mutex> guard(g_standIns.lock);
    out = g_standIns.catalogList;
    return true;
}

bool Gb_FetchDetails(GbMod& mod, std::string& error)
{
    {
        std::lock_guard<std::mutex> guard(g_standIns.lock);
        g_standIns.detailsRequested.push_back(mod.id);
    }
    WaitWhileHeld(g_standIns.holdDetailsFetch);
    std::lock_guard<std::mutex> guard(g_standIns.lock);
    if (!g_standIns.detailsFetchWorks || g_standIns.detailsFailFor.count(mod.id))
    {
        error = "details down";
        return false;
    }
    mod.details = true;
    mod.files = g_standIns.filesById[mod.id];
    return true;
}

// ---------------------------------------------------------------- download, checksum, installer

bool Http_Download(const std::string& url, const fs::path& file, std::string& error, HttpProgress* progress, uint64_t maxBytes)
{
    ++g_standIns.downloadCount;
    g_standIns.downloadUrl = url;
    g_standIns.downloadFile = file;
    g_standIns.downloadLimit = maxBytes;
    if (!progress)
    {
        error = "no progress record";
        return false;
    }
    if (!g_standIns.downloadWorks)
    {
        error = "boom";
        return false;
    }
    std::ofstream(file) << "x";
    return true;
}

bool Md5_File(const fs::path&, uint8_t out[16])
{
    if (!g_standIns.md5Readable) return false;
    for (int index = 0; index < 16; ++index) out[index] = g_standIns.fileMd5[index];
    return true;
}

InstallResult ModInstall_Archive(const fs::path& archive, const InstallSource& source, const InstallTargets& targets,
                                 std::atomic<bool>* cancel)
{
    ++g_standIns.installCount;
    g_standIns.installArchive = archive;
    g_standIns.archiveExistedDuringInstall = fs::exists(archive);
    g_standIns.installSource = source;
    g_standIns.installTargets = targets;
    g_standIns.installCancel = cancel;
    if (targets.status) targets.status("unpacking a big file");
    g_standIns.insideInstall = true;
    WaitWhileHeld(g_standIns.holdInstall);
    g_standIns.insideInstall = false;
    if (g_standIns.installThrows == 1) throw std::bad_alloc();
    if (g_standIns.installThrows == 2) throw std::runtime_error("zip broke");
    return g_standIns.installAnswer;
}

bool ModInstall_Remove(const InstallTargets& targets, uint64_t modId, std::string& message)
{
    ++g_standIns.removeByIdCount;
    g_standIns.removedId = modId;
    g_standIns.removalHadStatus = static_cast<bool>(targets.status);
    message = "removed the record";
    return g_standIns.removalWorks;
}

bool ModInstall_RemoveFolder(const InstallTargets& targets, const std::string& folder, std::string& message)
{
    ++g_standIns.removeFolderCount;
    g_standIns.removedFolder = folder;
    g_standIns.removalHadStatus = static_cast<bool>(targets.status);
    message = "removed the folder";
    return g_standIns.removalWorks;
}

fs::path ModInstall_TexturesDir(const std::string& configuredDir)
{
    return fs::path("/textures") / configuredDir;
}

std::vector<std::string> ModInstall_DiscFiles(const fs::path&)
{
    return { "files/a.bin" };
}

// ---------------------------------------------------------------- disc image

fs::path ImagePatch_SourceImage(const fs::path& installDir)
{
    g_standIns.sourceImageAskedFor = installDir;
    return installDir / "game.iso";
}

std::string ImagePatch_SetSourceImage(const fs::path& installDir, const fs::path& image, const std::string& gameId)
{
    g_standIns.checkedInstallDir = installDir;
    g_standIns.checkedImage = image;
    g_standIns.checkedGameId = gameId;
    return g_standIns.imageRefusal;
}

ImagePatchResult ImagePatch_Convert(const fs::path& image, const fs::path& installDir, const fs::path& workDir,
                                    const std::vector<ImagePatchJob>&, std::atomic<bool>*, const ImagePatchStatus&,
                                    ImagePatchMemory)
{
    g_standIns.patchImage = image;
    g_standIns.patchInstallDir = installDir;
    g_standIns.patchWorkDir = workDir;
    return {};
}

bool Dialog_PickDiscImage(fs::path& out)
{
    out = g_standIns.pickedImage;
    return g_standIns.pickerChoosesImage;
}

// ---------------------------------------------------------------- game, build, libraries

const GameInfo* Game_Current()
{
    return g_standIns.gameIsCurrent ? &g_standIns.game : nullptr;
}

GameBuildState GameBuild_Peek()
{
    return g_standIns.buildState;
}

bool GameBuild_Start(const GameInfo&, std::string& error, const std::vector<fs::path>& mods, GameBuildMode)
{
    ++g_standIns.buildStartCount;
    g_standIns.buildStartMods = mods;
    if (!g_standIns.buildStarts) error = "no compiler";
    return g_standIns.buildStarts;
}

bool GameBuild_Available(std::string& why)
{
    if (!g_standIns.buildAvailable) why = "the build kit is missing";
    return g_standIns.buildAvailable;
}

void GameBuild_Cancel()
{
}

fs::path GameDll_PathFor(const GameInfo&, const std::string& profile)
{
    return g_standIns.libraryFolder / (profile + ".lib");
}

fs::path GameDll_LoadedPath()
{
    return g_standIns.loadedLibrary;
}

std::vector<fs::path> GameDll_OtherBuilds(const GameInfo&, uint64_t* bytes)
{
    ++g_standIns.otherBuildsQueries;
    if (bytes) *bytes = g_standIns.otherBuildBytes;
    return std::vector<fs::path>(static_cast<size_t>(g_standIns.otherBuildCount), fs::path("other.lib"));
}

bool GameDll_RemoveOtherBuilds(const GameInfo&, std::string& error)
{
    ++g_standIns.removeOtherBuildsCount;
    if (g_standIns.otherBuildCountAfterRemove >= 0) g_standIns.otherBuildCount = g_standIns.otherBuildCountAfterRemove;
    error = g_standIns.removeOtherBuildsError;
    return error.empty();
}

// ---------------------------------------------------------------- platform, settings, other tabs

uint64_t Platform_TickMs()
{
    return g_standIns.tickMs;
}

void Platform_Restart(bool, bool)
{
    throw RestartRequested{};
}

void Shell_OpenUrl(const std::string&)
{
}

void Shell_OpenFolder(const fs::path&)
{
}

bool Config_Save()
{
    ++g_standIns.configSaves;
    return true;
}

int SettingsUI_PadTab(int selected, int count, bool outer)
{
    g_standIns.padSelected = selected;
    g_standIns.padCount = count;
    g_standIns.padOuter = outer;
    return -1;
}

bool SettingsUI_TabItem(const char* name, int index, int, bool select)
{
    g_standIns.selectRequests[g_standIns.frameNumber][index] = select;
    const bool open = select || g_standIns.tabToOpen == index;
    return ImGui::BeginTabItem(name, nullptr, open ? ImGuiTabItemFlags_SetSelected : 0);
}

void GeckoUI_Draw(SettingsHost, const std::string&, std::string&)
{
    ++g_standIns.geckoDraws;
}

void AchievementsUI_ModsNote()
{
    ++g_standIns.achievementsNotes;
}

ImTextureID UiImage_Get(const std::string&, ImVec2*)
{
    return ImTextureID_Invalid;
}

void Log_Write(int level, const std::string& text)
{
    std::lock_guard<std::mutex> guard(g_standIns.lock);
    g_standIns.logLines.push_back(std::to_string(level) + " " + text);
}

// ---------------------------------------------------------------- Dear ImGui test-engine hooks

void ImGuiTestEngineHook_ItemAdd(ImGuiContext* context, ImGuiID id, const ImRect& box, const ImGuiLastItemData* itemData)
{
    DrawnItem item;
    item.id = id;
    item.window = context->CurrentWindow ? context->CurrentWindow->Name : "";
    item.box = box;
    item.disabled = itemData && (itemData->ItemFlags & ImGuiItemFlags_Disabled) != 0;
    g_standIns.drawnItems.push_back(item);
}

void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID id, const char* label, ImGuiItemStatusFlags)
{
    for (auto item = g_standIns.drawnItems.rbegin(); item != g_standIns.drawnItems.rend(); ++item)
        if (item->id == id)
        {
            if (item->label.empty() && label) item->label = label;
            return;
        }
}

void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...)
{
}

const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID)
{
    return nullptr;
}
