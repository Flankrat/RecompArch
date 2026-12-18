// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// recomparch_mods_ui_test: stand-ins for every function outside runtime/ui/mods_ui.cpp that the
// Mods tab calls (mods folder scan, install records, GameBanana, download, installer, disc image,
// game build and library, platform, settings tab bar, Gecko view, log). Each one records how it
// was called and answers from the fields of g_standIns, so a check sets the answer first and
// looks at the record afterwards. Dear ImGui itself is the real library (core only, no backend),
// built with its test-engine hooks, which stand_ins.cpp implements to list the items each frame
// draws (label, rectangle, disabled or not): that is how the checks find a control to click.
#include "config.h"
#include "game.h"
#include "cpu/game_build.h"
#include "mods/code_mods.h"
#include "mods/gamebanana.h"
#include "mods/mod_install.h"
#include "mods/mods.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

// One item that Dear ImGui registered while the last frame was drawn.
struct DrawnItem
{
    ImGuiID id = 0;
    std::string label;    // as given to the widget, "##" part included; empty for items without one
    std::string window;   // name of the window it was drawn in
    ImRect box;
    bool disabled = false;
};

// Thrown by the Platform_Restart stand-in (the real one never returns).
struct RestartRequested
{
};

struct StandIns
{
    // Guards the fields that worker threads of the tab touch: catalogList, filesById,
    // detailsRequested, detailsFailFor and logLines.
    std::mutex lock;

    // mods folder (mods/mods.h, mods/mod_install.h, mods/code_mods.h)
    std::vector<ModInfo> modsOnDisk;   // what Mods_Scan finds; settings decide order and switches
    std::vector<ModInfo> loadedMods;   // Mods_Loaded
    std::vector<InstalledMod> installRecords;
    std::map<std::string, CodeModInfo> codeByFolder;
    std::map<std::string, CodeModBuild> buildStateByFolder;   // missing: CodeModBuild::Missing
    int scanCount = 0;

    // GameBanana (mods/gamebanana.h)
    std::vector<GbMod> catalogList;
    std::map<uint64_t, std::vector<GbFile>> filesById;
    std::atomic<bool> listFetchWorks{ true }, detailsFetchWorks{ true };
    std::atomic<bool> holdListFetch{ false }, holdDetailsFetch{ false }, holdInstall{ false };
    std::atomic<bool> releaseHeld{ false };   // lets every held worker go on
    std::atomic<int> listFetchCount{ 0 };
    std::vector<uint64_t> detailsRequested;
    std::set<uint64_t> detailsFailFor;   // details of these mods fail even while detailsFetchWorks (under lock)

    // download, checksum and installer (net/http.h, platform/md5.h, mods/mod_install.h)
    std::atomic<int> downloadCount{ 0 }, installCount{ 0 };
    std::atomic<bool> downloadWorks{ true }, md5Readable{ true }, insideInstall{ false };
    std::string downloadUrl;
    std::filesystem::path downloadFile;
    uint64_t downloadLimit = 0;
    uint8_t fileMd5[16] = {};
    int installThrows = 0;   // 1: std::bad_alloc, 2: std::runtime_error("zip broke")
    InstallResult installAnswer;
    InstallSource installSource;
    InstallTargets installTargets;
    std::filesystem::path installArchive;
    bool archiveExistedDuringInstall = false;
    std::atomic<bool>* installCancel = nullptr;

    // removal
    int removeByIdCount = 0, removeFolderCount = 0;
    uint64_t removedId = 0;
    std::string removedFolder;
    bool removalWorks = true;
    bool removalHadStatus = false;

    // disc image (mods/image_patch.h, platform/ui.h)
    std::filesystem::path sourceImageAskedFor;   // ImagePatch_SourceImage's argument
    std::filesystem::path patchImage, patchInstallDir, patchWorkDir;
    std::filesystem::path checkedInstallDir, checkedImage;
    std::string checkedGameId;
    std::string imageRefusal;   // empty: ImagePatch_SetSourceImage accepts the image
    bool pickerChoosesImage = true;
    std::filesystem::path pickedImage = "/images/picked.iso";

    // game, its build and its libraries (game.h, cpu/game_build.h, cpu/game_dll.h)
    bool gameIsCurrent = false;
    GameInfo game{};
    GameBuildState buildState;
    bool buildAvailable = true;
    bool buildStarts = true;
    int buildStartCount = 0;
    std::vector<std::filesystem::path> buildStartMods;
    std::filesystem::path libraryFolder, loadedLibrary;
    int otherBuildsQueries = 0, otherBuildCount = 0;
    uint64_t otherBuildBytes = 0;
    int removeOtherBuildsCount = 0;
    std::string removeOtherBuildsError;
    int otherBuildCountAfterRemove = -1;   // >= 0: GameDll_RemoveOtherBuilds leaves this many builds
    std::atomic<uint64_t> tickMs{ 0 };   // Platform_TickMs; read by the details worker thread too

    // platform, settings and the rest
    int configSaves = 0, achievementsNotes = 0, geckoDraws = 0;
    std::vector<std::string> logLines;   // "<level> <text>"

    // the settings tab bar (ui/settings_ui.h)
    int frameNumber = 0;   // counted by the test's frame driver
    int tabToOpen = -1;    // sub-view the test opens on this frame, -1 for none
    int padSelected = -9, padCount = -9;
    bool padOuter = true;
    std::map<int, std::map<int, bool>> selectRequests;   // frame -> sub-view -> select argument

    // Dear ImGui items of the frame being drawn
    std::vector<DrawnItem> drawnItems;
};

extern StandIns g_standIns;
