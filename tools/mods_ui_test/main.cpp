// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_mods_ui_test: checks the Mods tab (runtime/ui/mods_ui.cpp) against its behaviour
// specification (B1e spec with addenda 1-4, and the B1 follow-up batch 3 changes, checks T-*):
// the status line and outcome of jobs, load-order moves and switches, installs, updates and
// removal requests, the needs-disc-image flag, the focus request of keyboard/controller
// activation, the spacing of details retries, buttons that wait for a running job, the failure
// lines, help texts and the test aids. The real mods_ui.cpp is compiled into this file (its
// helpers live in an unnamed namespace), with the stand-ins of stand_ins.cpp for everything it
// calls outside itself and the real Dear ImGui without a backend: each frame is drawn in a
// headless context, its text read through ImGui's log-to-clipboard, and its controls clicked
// through the test-engine item list.
// Workers of the tab run as in the program (detached threads) against stand-ins that the checks
// can hold and release. Builds a fresh temporary folder of its own and removes it at the end.
// Usage: recomparch_mods_ui_test   (prints PASS/FAIL per check; exit code = number of failures)
// MODS_UI_CPP may name another copy of the file under test (mutation runs).
#ifndef MODS_UI_CPP
#define MODS_UI_CPP "ui/mods_ui.cpp"
#endif
#include MODS_UI_CPP

#include "stand_ins.h"

#include <cfloat>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace
{

int s_checks = 0, s_failed = 0;
std::string LastFrameSummary();

// A failed check also prints what the last frame showed, to see why.
void Check(const char* name, bool passed)
{
    ++s_checks;
    if (!passed) ++s_failed;
    std::printf("%s %s\n", passed ? "PASS" : "FAIL", name);
    if (!passed) std::printf("%s", LastFrameSummary().c_str());
    std::fflush(stdout);
}

void SetEnvironment(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

void Pause(int milliseconds = 1)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

// ---------------------------------------------------------------- one frame of the tab

constexpr int kViewMine = 0, kViewBrowse = 1, kViewNone = -1;

struct FrameRecord
{
    bool changed = false;            // what ModsUI_Draw returned
    std::string text;                // everything the frame wrote, one log line per text item
    bool hasHelp = false;
    std::string help;
    std::vector<DrawnItem> items;    // controls and windows the frame registered
    float contentRight = 0.0f;       // right edge of what the host window holds, from its left
};

FrameRecord s_frame;
std::string s_clipboard;
SettingsHost s_host = SettingsHost::Launcher;
int s_view = kViewNone;

bool DrawFrame()
{
    ImGuiIO& io = ImGui::GetIO();
    io.DeltaTime = 1.0f / 60.0f;
    GImGui->TestEngineHookItems = true;
    g_standIns.tabToOpen = s_view;
    ++g_standIns.frameNumber;
    g_standIns.drawnItems.clear();
    s_clipboard.clear();

    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(1500.0f, 3900.0f));
    ImGui::Begin("host", nullptr,
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
    ImGui::LogToClipboard();
    const char* help = nullptr;
    const bool changed = ModsUI_Draw(s_host, help);
    s_frame.hasHelp = help != nullptr;
    s_frame.help = help ? help : "";
    ImGui::LogFinish();
    ImGuiWindow* host = ImGui::GetCurrentWindow();
    s_frame.contentRight = host->DC.CursorMaxPos.x - host->Pos.x;
    ImGui::End();
    ImGui::EndFrame();

    s_frame.changed = changed;
    s_frame.text = s_clipboard;
    s_frame.items = g_standIns.drawnItems;
    return changed;
}

// Opens a sub-view: the tab bar shows a newly selected tab from the frame after the one that
// selects it, so two frames are drawn.
void ShowView(int view)
{
    s_view = view;
    DrawFrame();
    DrawFrame();
}

bool Shows(const std::string& part)
{
    return s_frame.text.find(part) != std::string::npos;
}

std::string VisiblePart(const std::string& label)
{
    if (label.rfind("##", 0) == 0) return label;
    return label.substr(0, label.find("##"));
}

// The occurrence-th item of the last frame with this label (exact, or its part before "##"),
// optionally only in a window whose name contains windowPart.
const DrawnItem* FindItem(const std::string& label, int occurrence = 0, const char* windowPart = nullptr)
{
    for (const DrawnItem& item : s_frame.items)
    {
        if (item.label != label && VisiblePart(item.label) != label) continue;
        if (windowPart && item.window.find(windowPart) == std::string::npos) continue;
        if (occurrence-- == 0) return &item;
    }
    return nullptr;
}

int CountItems(const std::string& label)
{
    int count = 0;
    while (FindItem(label, count)) ++count;
    return count;
}

void MoveMouse(ImVec2 point)
{
    ImGui::GetIO().AddMousePosEvent(point.x, point.y);
}

// Takes the mouse off the window and the keyboard/controller focus off every item (a focused item
// gives its help while the keyboard/controller cursor shows), so the next frame starts with no help
// from either.
void MoveMouseAway()
{
    MoveMouse(ImVec2(-FLT_MAX, -FLT_MAX));
    ImGui::FocusWindow(nullptr);
    DrawFrame();
}

// Presses and releases the left button over the item, over three frames; true when any of them
// reported a changed mod setup.
bool ClickItem(const std::string& label, int occurrence = 0, const char* windowPart = nullptr)
{
    const DrawnItem* item = FindItem(label, occurrence, windowPart);
    if (!item)
    {
        std::printf("  (nothing labelled \"%s\" to click)\n", label.c_str());
        return false;
    }
    ImGuiIO& io = ImGui::GetIO();
    MoveMouse(item->box.GetCenter());
    bool changed = DrawFrame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    changed = DrawFrame() || changed;
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    changed = DrawFrame() || changed;
    return changed;
}

void HoverPoint(ImVec2 point)
{
    MoveMouse(point);
    DrawFrame();
    DrawFrame();
}

void HoverItem(const std::string& label, int occurrence = 0)
{
    if (const DrawnItem* item = FindItem(label, occurrence)) HoverPoint(item->box.GetCenter());
}

void PressKey(ImGuiKey key)
{
    ImGuiIO& io = ImGui::GetIO();
    io.AddKeyEvent(key, true);
    DrawFrame();
    io.AddKeyEvent(key, false);
    DrawFrame();
}

// Label of the item the keyboard/controller cursor is on, "" for none or an unlabelled one.
std::string FocusedLabel()
{
    const ImGuiID focused = GImGui->NavId;
    for (const DrawnItem& item : s_frame.items)
        if (item.id == focused && focused != 0) return VisiblePart(item.label);
    return "";
}

std::string LastFrameSummary()
{
    std::string summary = "  | help: " + (s_frame.hasHelp ? s_frame.help.substr(0, 200) : std::string("(none)")) + "\n";
    std::string text = s_frame.text.substr(0, 3000);
    size_t lineStart = 0;
    while (lineStart < text.size())
    {
        const size_t lineEnd = text.find('\n', lineStart);
        summary += "  | " + text.substr(lineStart, std::min<size_t>(lineEnd, text.size()) - lineStart).substr(0, 160) + "\n";
        if (lineEnd == std::string::npos) break;
        lineStart = lineEnd + 1;
    }
    return summary;
}

// ---------------------------------------------------------------- waiting for the tab's workers

bool CatalogQuiet()
{
    const std::shared_ptr<GameBananaCatalog> catalog = TabState().catalog;
    std::lock_guard<std::mutex> guard(catalog->catalogMutex);
    return catalog->catalogState != CatalogState::Loading && catalog->pendingDetailIds.empty();
}

void WaitForCatalog()
{
    for (int round = 0; round < 5000 && !CatalogQuiet(); ++round) Pause();
}

CatalogState CatalogStateNow()
{
    const std::shared_ptr<GameBananaCatalog> catalog = TabState().catalog;
    std::lock_guard<std::mutex> guard(catalog->catalogMutex);
    return catalog->catalogState;
}

// Draws frames until the running job has been collected; returns how many reported a change.
int FramesUntilJobCollected()
{
    int changes = 0;
    for (int round = 0; round < 5000; ++round)
    {
        if (DrawFrame()) ++changes;
        if (!TabState().runningJob) break;
        Pause();
    }
    return changes;
}

int RunJob(const GbMod& modEntry, const GbFile& fileEntry)
{
    StartInstallJob(modEntry, fileEntry);
    return FramesUntilJobCollected();
}

int DetailsRequestedFor(uint64_t modId)
{
    std::lock_guard<std::mutex> guard(g_standIns.lock);
    int count = 0;
    for (uint64_t requested : g_standIns.detailsRequested) count += requested == modId ? 1 : 0;
    return count;
}

bool LogHas(const std::string& first, const std::string& second = "", const std::string& third = "")
{
    std::lock_guard<std::mutex> guard(g_standIns.lock);
    for (const std::string& line : g_standIns.logLines)
        if (line.find(first) != std::string::npos && line.find(second) != std::string::npos &&
            line.find(third) != std::string::npos)
            return true;
    return false;
}

void ClearLog()
{
    std::lock_guard<std::mutex> guard(g_standIns.lock);
    g_standIns.logLines.clear();
}

// Replaces the files of a catalog entry, as if its details had come with them.
void SetCatalogFiles(uint64_t modId, const std::vector<GbFile>& files)
{
    const std::shared_ptr<GameBananaCatalog> catalog = TabState().catalog;
    std::lock_guard<std::mutex> guard(catalog->catalogMutex);
    if (GbMod* entry = CatalogModById(*catalog, modId))
    {
        entry->files = files;
        entry->details = true;
    }
}

// Makes a catalog entry lose its details again, so the next look at it fetches them anew.
void ForgetCatalogDetails(uint64_t modId)
{
    const std::shared_ptr<GameBananaCatalog> catalog = TabState().catalog;
    std::lock_guard<std::mutex> guard(catalog->catalogMutex);
    if (GbMod* entry = CatalogModById(*catalog, modId))
    {
        entry->files.clear();
        entry->details = false;
    }
}

// Draws one frame and waits until the details workers it started are done.
void DrawFrameAndWait()
{
    DrawFrame();
    WaitForCatalog();
}

ModInfo ModFolder(const std::string& folder, bool forRelease = true, size_t fileCount = 2)
{
    ModInfo modEntry;
    modEntry.folder = folder;
    modEntry.title = "Title " + folder;
    modEntry.dir = fs::path(g_config.modsDir) / folder;
    modEntry.forRelease = forRelease;
    modEntry.fileCount = fileCount;
    return modEntry;
}

bool SettingsAre(const std::vector<std::pair<std::string, bool>>& expected)
{
    if (g_config.mods.size() != expected.size()) return false;
    for (size_t index = 0; index < expected.size(); ++index)
        if (g_config.mods[index].folder != expected[index].first || g_config.mods[index].enabled != expected[index].second)
            return false;
    return true;
}

std::string LongReason(const std::string& start)
{
    std::string reason = start;
    for (int word = 0; word < 400; ++word) reason += " step" + std::to_string(word);
    return reason;
}

}  // namespace

int main()
{
    // The test aids are read once, at the first draw (B1e-81..83): set them before anything.
    SetEnvironment("RECOMP_UI_SHOT_MODS", "Browse");
    SetEnvironment("RECOMP_UI_SHOT_MODS_SELECT", "42");
    SetEnvironment("RECOMP_MODS_AUTOINSTALL", "77");

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root = fs::temp_directory_path() / ("recomparch_mods_ui_test_" + std::to_string(stamp));
    const fs::path modsFolder = root / "mods";
    const fs::path dataFolder = root / "data";
    fs::create_directories(modsFolder);
    g_config.modsDir = modsFolder.string();
    g_config.texturePackDir = "packs";
    g_standIns.libraryFolder = root / "libraries";
    fs::create_directories(g_standIns.libraryFolder);

    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1600.0f, 4000.0f);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) {
        s_clipboard = text ? text : "";
    };

    GbMod cool;
    cool.id = 77;
    cool.name = "Cool Mod";
    cool.author = "Ann";
    cool.version = "1.0";
    cool.modified = 300;
    cool.url = "https://gamebanana.com/mods/77";
    GbFile oldFile, newFile;
    oldFile.id = 4;
    oldFile.name = "old.zip";
    oldFile.url = "https://files.example/old";
    oldFile.archived = true;
    oldFile.size = 10;
    oldFile.added = 50;
    newFile.id = 5;
    newFile.name = "cool mod (v2).zip";
    newFile.url = "https://files.example/new";
    newFile.size = 1000;
    newFile.added = 123;

    // ---- A: test aids (B1e-81..83, addendum 1 rule 3)
    g_standIns.catalogList = { cool };
    g_standIns.filesById[77] = {};
    g_standIns.listFetchWorks = false;
    g_standIns.modsOnDisk = { ModFolder("Alpha") };
    g_config.mods = { ModSetting{ "Alpha", true } };
    ModsUI_SetRelease("GAME01", dataFolder.string());
    for (int round = 0; round < 12; ++round)
    {
        DrawFrame();
        WaitForCatalog();
    }
    {
        auto& asked = g_standIns.selectRequests;
        Check("[A1] B1e-81: the forced sub-view is asked for on the first two draws only",
              asked[1][kViewBrowse] && asked[2][kViewBrowse] && !asked[3][kViewBrowse] && !asked[1][kViewMine] &&
                  !asked[1][2]);
    }
    Check("[A2] B1e-6: the pad shortcut is asked for the inner bar of three sub-views",
          g_standIns.padCount == 3 && !g_standIns.padOuter && g_standIns.padSelected == kViewBrowse);
    Check("[A3] B1e-83, addendum 1 rule 3: after a failed catalog load the aid waits without loading again",
          g_standIns.listFetchCount == 1 && g_standIns.downloadCount == 0);
    Check("[A4] B1e-40: a failed list shows its reason", Shows("could not be loaded: net down"));

    g_standIns.listFetchWorks = true;
    StartCatalogLoad();
    WaitForCatalog();
    for (int round = 0; round < 6; ++round)
    {
        DrawFrame();
        WaitForCatalog();
    }
    Check("[A5] addendum 1 rule 3: details without any file start nothing and log nothing",
          DetailsRequestedFor(77) >= 1 && g_standIns.downloadCount == 0 && !LogHas("fetching"));
    SetCatalogFiles(77, { oldFile, newFile });
    for (int round = 0; round < 5000 && (g_standIns.downloadCount == 0 || TabState().runningJob); ++round)
    {
        DrawFrame();
        Pause();
    }
    for (int round = 0; round < 5; ++round) DrawFrame();
    Check("[A6] B1e-83: the aid installs the newest file that is not archived, once",
          g_standIns.downloadCount == 1 && g_standIns.installCount == 1 && g_standIns.downloadUrl == newFile.url &&
              g_standIns.installSource.fileId == 5);
    Check("[A7] B1e-82: the preselected mod is selected while nothing else is", TabState().browser.selectedModId == 42);
    Check("[A8] B1e-5: the achievements note is drawn once on every draw",
          g_standIns.achievementsNotes == g_standIns.frameNumber);
    Check("[A9] section 1: help is null while nothing is hovered or focused", !s_frame.hasHelp);

    // ---- B: an install job from start to end (B1e-59..66, L3)
    s_view = kViewMine;
    g_standIns.modsOnDisk = { ModFolder("Alpha"), ModFolder("CoolA"), ModFolder("CoolB") };
    g_config.mods = { ModSetting{ "Alpha", true }, ModSetting{ "CoolB", true } };
    g_standIns.installAnswer = InstallResult{};
    g_standIns.installAnswer.ok = true;
    g_standIns.installAnswer.message = "Installed Cool Mod";
    g_standIns.installAnswer.modFolders = { "CoolA", "CoolB" };
    g_standIns.installAnswer.notes = { "note one" };
    newFile.md5 = "ABCDEF0123456789ABCDEF0123456789";
    {
        const uint8_t digest[16] = { 0xAB, 0xCD, 0xEF, 0x01, 0x23, 0x45, 0x67, 0x89,
                                     0xAB, 0xCD, 0xEF, 0x01, 0x23, 0x45, 0x67, 0x89 };
        for (int index = 0; index < 16; ++index) g_standIns.fileMd5[index] = digest[index];
    }
    ClearLog();
    int scansBefore = g_standIns.scanCount;
    int changes = RunJob(cool, newFile);
    Check("[B1] B1e-66: a good job is collected once and reports a change on that draw only", changes == 1);
    Check("[B2] B1e-62: the download goes into .download under a safe name, capped at twice its size plus 1 MiB",
          g_standIns.downloadFile == modsFolder / ".download" / "5_cool_mod__v2_.zip" &&
              g_standIns.downloadLimit == 2000ull + (1ull << 20));
    {
        const InstallSource& source = g_standIns.installSource;
        Check("[B3] B1e-61: the install source comes from the mod and the file, the version from the mod when the file has none",
              source.modId == 77 && source.fileId == 5 && source.name == "Cool Mod" && source.author == "Ann" &&
                  source.fileName == "cool mod (v2).zip" && source.fileAdded == 123 && source.version == "1.0");
    }
    {
        const InstallTargets& targets = g_standIns.installTargets;
        bool patchCallRight = false;
        if (targets.imagePatch)
        {
            targets.imagePatch({}, nullptr, {});
            patchCallRight = g_standIns.patchImage == dataFolder / "game.iso" &&
                             g_standIns.patchInstallDir == dataFolder &&
                             g_standIns.patchWorkDir == modsFolder / ".image_patch";
        }
        Check("[B4] B1e-60: the targets name the folders, the game, the disc files and image, and patch through the image",
              targets.modsDir == modsFolder && targets.texturesDir == fs::path("/textures/packs") &&
                  targets.gameId == "GAME01" && targets.discFiles.size() == 1 &&
                  targets.discImage == dataFolder / "game.iso" && targets.status && targets.recycle && patchCallRight);
    }
    Check("[B5] B1e-64: the installer gets the downloaded file and the job's cancel flag",
          g_standIns.archiveExistedDuringInstall && g_standIns.installArchive == g_standIns.downloadFile &&
              g_standIns.installCancel != nullptr);
    Check("[B6] B1e-65: the download and its folder are gone afterwards",
          !fs::exists(g_standIns.downloadFile) && !fs::exists(modsFolder / ".download"));
    Check("[B7] B1e-66: the outcome is the message with the notes, a success, and the folder is scanned again",
          TabState().lastOutcome.message == "Installed Cool Mod\nnote one" && TabState().lastOutcome.succeeded &&
              g_standIns.scanCount == scansBefore + 1);
    {
        // T-VAR-1 (B1-fu3 item 4): CoolB had a setting (on) ahead of the install, CoolA none.
        const std::vector<ModInfo>& listed = TabState().installedMods.scannedMods;
        const bool listOrder = listed.size() == 3 && listed[0].folder == "Alpha" && listed[1].folder == "CoolA" &&
                               listed[1].enabled && listed[2].folder == "CoolB" && !listed[2].enabled;
        Check("[B8] T-VAR-1: the first variant is on and comes before the others, which follow it switched off",
              SettingsAre({ { "Alpha", true }, { "CoolA", true }, { "CoolB", false } }) && listOrder);
    }
    Check("[B9] L3: the start of a job is logged with the mod, the file and the listed size",
          LogHas("1 mods:", "Cool Mod", "1000") && LogHas("cool mod (v2).zip"));
    DrawFrame();
    Check("[B10] B1e-2: the outcome is shown in the status area", Shows("Installed Cool Mod") && Shows("note one"));

    g_standIns.installAnswer.modFolders.clear();
    g_standIns.installAnswer.notes.clear();
    GbFile versioned = newFile;
    versioned.version = "2.5";
    versioned.size = 0;
    versioned.md5 = "abcde";
    int installsBefore = g_standIns.installCount;
    RunJob(cool, versioned);
    const uint64_t capWithoutSize = g_standIns.downloadLimit;
    const bool shortChecksumInstalled = TabState().lastOutcome.succeeded && g_standIns.installCount == installsBefore + 1;
    Check("[B11] B1e-61: the file's own version wins over the mod's", g_standIns.installSource.version == "2.5");
    versioned.size = 3ull << 30;
    RunJob(cool, versioned);
    Check("[B12] B1e-62: without a listed size, or with a huge one, the cap is the largest download",
          capWithoutSize == kHttpMaxDownload && g_standIns.downloadLimit == kHttpMaxDownload);

    GbFile damaged = newFile;
    damaged.md5 = "00000000000000000000000000000000";
    installsBefore = g_standIns.installCount;
    scansBefore = g_standIns.scanCount;
    changes = RunJob(cool, damaged);
    const bool damagedRefused = !TabState().lastOutcome.succeeded && g_standIns.installCount == installsBefore &&
                                TabState().lastOutcome.message.find("Cool Mod") != std::string::npos;
    Check("[B13] B1e-63: a 32-character MD5 that does not match fails before the installer; another length is not checked",
          damagedRefused && shortChecksumInstalled);
    Check("[B14] B1e-66: a failed job reports no change, scans nothing and still removes its download",
          changes == 0 && g_standIns.scanCount == scansBefore && !fs::exists(g_standIns.downloadFile) &&
              !fs::exists(modsFolder / ".download"));
    g_standIns.md5Readable = false;
    for (uint8_t& digestByte : g_standIns.fileMd5) digestByte = 0;
    RunJob(cool, damaged);
    Check("[B15] B1e-63: a download whose checksum cannot be read fails the check",
          !TabState().lastOutcome.succeeded && g_standIns.installCount == installsBefore);
    g_standIns.md5Readable = true;
    g_standIns.downloadWorks = false;
    RunJob(cool, newFile);
    {
        const std::string& message = TabState().lastOutcome.message;
        Check("[B16] M1: a failed download names the mod and the reason",
              !TabState().lastOutcome.succeeded && g_standIns.installCount == installsBefore &&
                  message.find("Cool Mod") != std::string::npos && message.find("boom") != std::string::npos);
    }
    g_standIns.downloadWorks = true;
    newFile.md5.clear();
    g_standIns.installThrows = 1;
    changes = RunJob(cool, newFile);
    const std::string outOfMemory = TabState().lastOutcome.message;
    g_standIns.installThrows = 2;
    RunJob(cool, newFile);
    const std::string otherError = TabState().lastOutcome.message;
    g_standIns.installThrows = 0;
    Check("[B17] M3, M4: an installer that throws fails the job, naming the mod and the memory or the error",
          changes == 0 && !TabState().lastOutcome.succeeded && outOfMemory.find("memory") != std::string::npos &&
              outOfMemory.find("Cool Mod") != std::string::npos && otherError.find("zip broke") != std::string::npos &&
              otherError.find("Cool Mod") != std::string::npos);

    // ---- C: a running job (B1e-2..4, B1e-59, addendum 2 rule 3, addendum 3 rule 2)
    g_standIns.modsOnDisk = { ModFolder("Alpha"), ModFolder("Beta") };
    g_config.mods = { ModSetting{ "Alpha", true }, ModSetting{ "Beta", true } };
    ScanModsFolder();
    MoveMouseAway();
    g_standIns.holdInstall = true;
    g_standIns.releaseHeld = false;
    TabState().lastOutcome.needsDiscImage = true;
    const int downloadsBefore = g_standIns.downloadCount;
    StartInstallJob(cool, newFile);
    Check("[C1] addendum 3 rule 2: starting a job clears the needs-disc-image flag", !TabState().lastOutcome.needsDiscImage);
    for (int round = 0; round < 5000 && !g_standIns.insideInstall; ++round) Pause();
    DrawFrame();
    Check("[C2] B1e-64: the installer's status lines replace the activity line", Shows("unpacking a big file"));
    const std::shared_ptr<InstallJob> firstJob = TabState().runningJob;
    StartInstallJob(cool, newFile);
    Pause(50);
    Check("[C3] B1e-59: a second start while a job runs does nothing",
          TabState().runningJob == firstJob && g_standIns.downloadCount == downloadsBefore + 1);
    Check("[C4] B1e-24: the remove controls are disabled while a job runs",
          CountItems("Remove") == 2 && FindItem("Remove", 0)->disabled && FindItem("Remove", 1)->disabled);
    HoverItem("Remove", 0);
    const bool disabledGaveHelp = s_frame.hasHelp;
    if (disabledGaveHelp) std::printf("  (help from a disabled control: %s)\n", s_frame.help.c_str());
    ClickItem("Stop");
    Check("[C5] B1e-4: Stop sets the cancel flag that the installer was given",
          g_standIns.installCancel && g_standIns.installCancel->load());
    g_standIns.releaseHeld = true;
    FramesUntilJobCollected();
    g_standIns.holdInstall = false;
    g_standIns.releaseHeld = false;
    HoverItem("Remove", 0);
    Check("[C6] addendum 2 rule 3: a disabled control under the mouse gives no help; enabled, it gives its own",
          !disabledGaveHelp && s_frame.hasHelp && s_frame.help.find("Takes this mod folder away") == 0);
    MoveMouseAway();

    // ---- D: the needs-disc-image flag and the disc image (B1e-66, B1e-68, addenda 1 rule 2, 3 rule 2, 4)
    const InstallResult goodAnswer = g_standIns.installAnswer;
    InstallResult imageAnswer;
    imageAnswer.needsImage = true;
    imageAnswer.message = "pick your image";
    const std::string pickLabel = "Pick the game's disc image...";
    g_standIns.installAnswer = imageAnswer;
    changes = RunJob(cool, newFile);
    DrawFrame();
    Check("[D1] B1e-68: an install that needs the disc image offers the control that picks it",
          changes == 0 && TabState().lastOutcome.needsDiscImage && Shows("pick your image") && FindItem(pickLabel));
    g_standIns.installAnswer = goodAnswer;
    RunJob(cool, newFile);
    DrawFrame();
    Check("[D2] addendum 3 rule 2: the next collected job without the request takes the control away",
          !TabState().lastOutcome.needsDiscImage && !FindItem(pickLabel));
    g_standIns.installAnswer = imageAnswer;
    RunJob(cool, newFile);
    RequestRemovalOfFolder("Alpha", "Title Alpha");
    CarryOutRemoval();
    DrawFrame();
    Check("[D3] addendum 3 rule 2: a removal replaces the message but keeps the flag and the control",
          TabState().lastOutcome.needsDiscImage && TabState().lastOutcome.message == "removed the folder" &&
              Shows("removed the folder") && FindItem(pickLabel));
    g_standIns.imageRefusal = "wrong game";
    int downloadsNow = g_standIns.downloadCount;
    const bool successBefore = TabState().lastOutcome.succeeded;   // D3's removal went well
    ClickItem(pickLabel);
    const bool failureAfterSuccess = !TabState().lastOutcome.succeeded;
    const bool refusedRight = TabState().lastOutcome.message == "wrong game" && TabState().lastOutcome.needsDiscImage &&
                              FindItem(pickLabel) && !TabState().runningJob && g_standIns.downloadCount == downloadsNow;
    TabState().lastOutcome.succeeded = false;
    ClickItem(pickLabel);
    const bool failureAfterFailure = !TabState().lastOutcome.succeeded && FindItem(pickLabel);
    Check("[D4] addendum 1 rule 2: a refused image shows the reason, keeps the control and starts nothing", refusedRight);
    Check("[D5] T-IMG-1: a refused image is a failed outcome (failure colour) after a success or a failure; the pick stays",
          successBefore && failureAfterSuccess && failureAfterFailure);
    Check("[D6] B1e-68: the image is checked for the data folder and the game",
          g_standIns.checkedInstallDir == dataFolder && g_standIns.checkedImage == g_standIns.pickedImage &&
              g_standIns.checkedGameId == "GAME01");
    g_standIns.pickerChoosesImage = false;
    g_standIns.imageRefusal = "should not be asked";
    ClickItem(pickLabel);
    Check("[D7] B1e-68: a cancelled pick changes nothing",
          TabState().lastOutcome.message == "wrong game" && !TabState().runningJob);
    g_standIns.pickerChoosesImage = true;
    g_standIns.imageRefusal.clear();
    g_standIns.installAnswer = goodAnswer;
    {
        const std::shared_ptr<GameBananaCatalog> catalog = TabState().catalog;
        std::lock_guard<std::mutex> guard(catalog->catalogMutex);
        catalog->catalogMods.clear();
    }
    downloadsNow = g_standIns.downloadCount;
    ClickItem(pickLabel);
    FramesUntilJobCollected();
    Check("[D8] addendum 1 rule 2: an accepted image runs the same install again from the tab's own copies",
          g_standIns.downloadCount == downloadsNow + 1 && g_standIns.installSource.modId == 77 &&
              g_standIns.installSource.fileId == 5 && !TabState().lastOutcome.needsDiscImage);

    // ---- E: removal requests (B1e-8, B1e-24, B1e-27, B1e-70, addendum 2 rule 4)
    g_config.mods = { ModSetting{ "Alpha", true }, ModSetting{ "Beta", true } };
    ScanModsFolder();
    MoveMouseAway();
    int folderRemovals = g_standIns.removeFolderCount;
    ClickItem("Remove", 0);
    DrawFrame();
    Check("[E1] B1e-24: an entry's remove control asks first, naming the mod's title",
          Shows("Take away \"Title Alpha\"?") && TabState().removal.isPending && TabState().removal.folderName == "Alpha" &&
              !TabState().removal.isWholeRecord);
    PressKey(ImGuiKey_Escape);
    PressKey(ImGuiKey_Escape);
    Check("[E2] addendum 2 rule 4: Escape does not close the removal dialog",
          Shows("Take away \"Title Alpha\"?") && TabState().removal.isPending);
    ClickItem("Keep it");
    DrawFrame();
    Check("[E3] B1e-8: keeping it closes the dialog and removes nothing",
          !Shows("Take away") && !TabState().removal.isPending && g_standIns.removeFolderCount == folderRemovals);
    ClickItem("Remove", 0);
    DrawFrame();
    scansBefore = g_standIns.scanCount;
    g_standIns.modsOnDisk = { ModFolder("Beta") };   // what the remover leaves on disk
    changes = ClickItem("Remove", 0, "mods_removal") ? 1 : 0;
    Check("[E4] B1e-70, T-REM-2: confirming removes that folder by name, reports a change, scans again and saves the setup",
          changes == 1 && g_standIns.removeFolderCount == folderRemovals + 1 && g_standIns.removedFolder == "Alpha" &&
              !g_standIns.removalHadStatus && g_standIns.scanCount > scansBefore &&
              TabState().lastOutcome.message == "removed the folder" && TabState().lastOutcome.succeeded &&
              !TabState().removal.isPending && SettingsAre({ { "Beta", true } }));
    g_standIns.modsOnDisk = { ModFolder("Alpha"), ModFolder("Beta") };
    g_config.mods = { ModSetting{ "Alpha", true }, ModSetting{ "Beta", true } };
    InstalledMod texturePack;
    texturePack.modId = 9;
    texturePack.name = "Shiny Pack";
    texturePack.textures = { "GAME01/shiny" };
    g_standIns.installRecords = { texturePack };
    ScanModsFolder();
    DrawFrame();
    const bool packListed = Shows("Texture packs from GameBanana") && Shows("Shiny Pack");
    g_standIns.removalWorks = false;
    ClickItem("Remove", CountItems("Remove") - 1);
    DrawFrame();
    const bool packNamed = Shows("Take away \"Shiny Pack\"?");
    // A partial removal: Alpha went, the remover still reports a failure. The saved setup must not
    // follow the folder that went (the tab's own list may).
    g_standIns.modsOnDisk = { ModFolder("Beta") };
    const int rescansBefore = g_standIns.scanCount;
    changes = ClickItem("Remove", 0, "mods_removal") ? 1 : 0;
    DrawFrame();
    Check("[E5] B1e-27, T-REM-1: a texture pack is removed by its record's mod ID; a failed removal is no change, "
          "leaves g_config.mods alone and shows the remover's message as a failure",
          packListed && packNamed && changes == 0 && g_standIns.removeByIdCount == 1 && g_standIns.removedId == 9 &&
              !TabState().lastOutcome.succeeded && TabState().lastOutcome.message == "removed the record" &&
              Shows("removed the record") && SettingsAre({ { "Alpha", true }, { "Beta", true } }) &&
              g_standIns.scanCount > rescansBefore);
    g_standIns.modsOnDisk = { ModFolder("Alpha"), ModFolder("Beta") };
    g_standIns.removalWorks = true;
    g_standIns.installRecords.clear();
    ScanModsFolder();

    // ---- F: a flagged file (B1e-51, B1e-52, addendum 2 rule 4)
    GbMod second = cool, third = cool;
    second.id = 2;
    second.name = "Second";
    second.modified = 200;
    third.id = 3;
    third.name = "Third";
    third.modified = 100;
    GbFile flagged;
    flagged.id = 6;
    flagged.name = "risky.zip";
    flagged.url = "https://files.example/risky";
    flagged.size = 1000;
    flagged.clean = false;
    GbFile secondFile;
    secondFile.id = 21;
    secondFile.name = "second.zip";
    secondFile.url = "https://files.example/second";
    secondFile.size = 2000;
    {
        std::lock_guard<std::mutex> guard(g_standIns.lock);
        g_standIns.catalogList = { cool, second, third };
        g_standIns.filesById[77] = { flagged };
        g_standIns.filesById[2] = { secondFile };
    }
    StartCatalogLoad();
    WaitForCatalog();
    SelectBrowserMod(77);
    ShowView(kViewBrowse);
    WaitForCatalog();
    DrawFrame();
    const bool warned = Shows("flagged this file");
    downloadsNow = g_standIns.downloadCount;
    ClickItem("Install (1 KB)");
    DrawFrame();
    Check("[F1] B1e-52: a flagged file shows the warning, and its install asks first",
          warned && Shows("raised a warning about \"risky.zip\"") && TabState().flaggedConfirmation.isPending &&
              g_standIns.downloadCount == downloadsNow);
    PressKey(ImGuiKey_Escape);
    PressKey(ImGuiKey_Escape);
    Check("[F2] addendum 2 rule 4: Escape does not close the flagged-file dialog",
          Shows("raised a warning about") && TabState().flaggedConfirmation.isPending);
    ClickItem("Cancel");
    DrawFrame();
    Check("[F3] B1e-52: cancel closes it and starts nothing",
          !Shows("raised a warning") && !TabState().flaggedConfirmation.isPending && g_standIns.downloadCount == downloadsNow);
    ClickItem("Install (1 KB)");
    DrawFrame();
    ClickItem("Install anyway");
    FramesUntilJobCollected();
    Check("[F4] B1e-52: install anyway starts the job for that file",
          g_standIns.downloadCount == downloadsNow + 1 && g_standIns.installSource.modId == 77 &&
              g_standIns.installSource.fileId == 6);
    MoveMouseAway();

    // ---- G: the details pane and keyboard/controller selection (B1e-46, B1e-49, B1e-51, addenda 1 rules 1 and 4, 2 rule 2)
    SetCatalogFiles(77, { oldFile, newFile });
    DrawFrame();
    const bool installWord = FindItem("Install (1 KB)") != nullptr;
    InstalledMod coolRecord;
    coolRecord.modId = 77;
    coolRecord.fileId = 1;
    coolRecord.name = "Cool Mod";
    g_standIns.installRecords = { coolRecord };
    ScanModsFolder();
    DrawFrame();
    const bool updateWord = FindItem("Update (1 KB)") != nullptr && !FindItem("Reinstall (1 KB)");
    g_standIns.installRecords[0].fileId = 5;
    ScanModsFolder();
    DrawFrame();
    const bool reinstallWord = FindItem("Reinstall (1 KB)") != nullptr && !FindItem("Update (1 KB)");
    Check("[G1] B1e-51: the main action reads install, update or reinstall, with the file's size",
          installWord && updateWord && reinstallWord);
    g_standIns.installRecords.clear();
    ScanModsFolder();

    // T-DET (B1-fu3 item 2): after a failed details fetch the mod waits 5000 ms (fake clock) before
    // the next one, for every caller; other mods are not held up; meanwhile the failure line shows.
    {
        std::lock_guard<std::mutex> guard(g_standIns.lock);
        g_standIns.detailsFailFor = { 3 };
    }
    const int requestsBefore = DetailsRequestedFor(3);
    const uint64_t firstFailure = 10000;   // the worker stamps the clock as it is while it runs
    g_standIns.tickMs = firstFailure;
    SelectBrowserMod(3);
    // Follow-up 146: the wait for the next try shows the failure; it used to read "Fetching..." all
    // through the wait, so a mod that always fails never showed that it had.
    auto loadingLineOnly = [] { return Shows("Fetching the details...") && !Shows("could not be fetched"); };
    auto failureLineOnly = [] { return Shows("The details could not be fetched.") && !Shows("Fetching the details..."); };
    bool failureShownInWait = true, firstFrameLoading = false;
    for (int frame = 0; frame < 60; ++frame)   // 60 frames within one second
    {
        DrawFrameAndWait();
        if (frame == 0) firstFrameLoading = loadingLineOnly();   // the frame that starts the fetch
        else failureShownInWait = failureShownInWait && failureLineOnly();
        if (frame < 59) g_standIns.tickMs += 16;
    }
    Check("[G2] T-DET-1: a failed details fetch is not tried again on every frame",
          DetailsRequestedFor(3) == requestsBefore + 1);
    Check("[G2e] follow-up 146: once the fetch has failed, the wait for the next try shows \"could not be fetched\"",
          firstFrameLoading && failureShownInWait);
    // Next attempts: not before 5000 ms after the last failure, then at once.
    bool spaced = true;
    uint64_t lastFailure = firstFailure;
    for (int attempt = 2; attempt <= 3; ++attempt)
    {
        g_standIns.tickMs = lastFailure + 4999;
        DrawFrameAndWait();
        spaced = spaced && failureLineOnly() && DetailsRequestedFor(3) == requestsBefore + attempt - 1;
        g_standIns.tickMs = lastFailure + 5000;
        DrawFrameAndWait();
        spaced = spaced && loadingLineOnly() && DetailsRequestedFor(3) == requestsBefore + attempt;
        lastFailure += 5000;
    }
    Check("[G2b] T-DET-2: the 2nd and 3rd fetches come 5000 ms after the failure before them, not sooner", spaced);
    // Mod 3 has just failed (at lastFailure); mod 2 has no details yet: its fetch starts on the frame
    // that shows it.
    const int secondBefore = DetailsRequestedFor(2);
    SelectBrowserMod(2);
    DrawFrameAndWait();
    Check("[G2c] T-DET-4: a failure of one mod does not hold up the details of another",
          DetailsRequestedFor(2) == secondBefore + 1);
    ForgetCatalogDetails(2);   // G4 and G5 need mod 2 still to fetch
    {
        std::lock_guard<std::mutex> guard(g_standIns.lock);
        g_standIns.detailsFailFor.clear();
    }
    SelectBrowserMod(3);
    g_standIns.tickMs = lastFailure + 4999;
    DrawFrameAndWait();
    const bool waitedAfterLast = DetailsRequestedFor(3) == requestsBefore + 3 && failureLineOnly();
    g_standIns.tickMs = lastFailure + 5000;
    DrawFrameAndWait();
    DrawFrame();
    const bool detailsShown = Shows("This mod has no files to download.") && !Shows("Fetching the details...");
    for (int frame = 0; frame < 5; ++frame)
    {
        g_standIns.tickMs += 6000;
        DrawFrameAndWait();
    }
    Check("[G2d] T-DET-3: once the wait is over one fetch that works shows the details, and no fetch follows",
          waitedAfterLast && detailsShown && DetailsRequestedFor(3) == requestsBefore + 4);

    g_standIns.holdDetailsFetch = true;
    g_standIns.releaseHeld = false;
    ClickItem("##entry", 0);
    Check("[G3] B1e-46: a mouse click selects the entry and asks for no focus move",
          TabState().browser.selectedModId == 77 && TabState().browser.mainActionFocusFrame == -1);
    PressKey(ImGuiKey_DownArrow);
    Check("[G4] B1e-46: moving the keyboard cursor onto another entry selects it", TabState().browser.selectedModId == 2);
    PressKey(ImGuiKey_Space);
    for (int round = 0; round < 3; ++round) DrawFrame();
    Check("[G5] addendum 2 rule 2: an activation waits while the details load",
          TabState().browser.mainActionFocusFrame >= 0 && Shows("Fetching the details...") &&
              FocusedLabel() != "Install (2 KB)");
    g_standIns.holdDetailsFetch = false;
    g_standIns.releaseHeld = true;
    WaitForCatalog();
    g_standIns.releaseHeld = false;
    for (int round = 0; round < 3; ++round) DrawFrame();
    Check("[G6] addendum 1 rule 4: then focus moves to the main action", FocusedLabel() == "Install (2 KB)");
    Check("[G7] addendum 2 rule 2: drawing the main action uses the request up", TabState().browser.mainActionFocusFrame == -1);

    // T-FOCUS-1 (B1-fu3 item 6): an activation whose details are still loading, then another entry
    // chosen before they come: the request is dropped, so focus stays out of the other entry's details.
    GbFile thirdFile;
    thirdFile.id = 31;
    thirdFile.name = "third.zip";
    thirdFile.url = "https://files.example/third";
    thirdFile.size = 3000;
    {
        std::lock_guard<std::mutex> guard(g_standIns.lock);
        g_standIns.filesById[3] = { thirdFile };
    }
    const std::string thirdAction = "Install (3 KB)";
    bool focusStayed[2] = { false, false };
    for (int way = 0; way < 2; ++way)   // 0: keyboard cursor moved onto entry 3; 1: mouse click on it
    {
        ForgetCatalogDetails(2);
        ForgetCatalogDetails(3);
        g_standIns.holdDetailsFetch = true;
        g_standIns.releaseHeld = false;
        MoveMouseAway();
        ClickItem("##entry", 0);
        PressKey(ImGuiKey_DownArrow);   // onto entry 2: selects it, its details start (held)
        PressKey(ImGuiKey_Space);       // activation: the focus request waits for the details
        const bool requestWaiting = TabState().browser.selectedModId == 2 && TabState().browser.mainActionFocusFrame >= 0;
        if (way == 0)
            PressKey(ImGuiKey_DownArrow);
        else
            ClickItem("##entry", 2);
        const bool movedOn = TabState().browser.selectedModId == 3;
        g_standIns.holdDetailsFetch = false;
        g_standIns.releaseHeld = true;
        WaitForCatalog();
        g_standIns.releaseHeld = false;
        for (int round = 0; round < 3; ++round) DrawFrame();
        focusStayed[way] = requestWaiting && movedOn && FindItem(thirdAction) && FocusedLabel() != thirdAction &&
                           TabState().browser.mainActionFocusFrame == -1;
        if (!focusStayed[way]) std::printf("  (way %d: focus on \"%s\")\n", way, FocusedLabel().c_str());
    }
    Check("[G8] T-FOCUS-1: a waiting request is dropped when the cursor moves to another entry", focusStayed[0]);
    Check("[G9] T-FOCUS-1: a waiting request is dropped when another entry is clicked", focusStayed[1]);
    // T-FOCUS-2: an activation of an entry whose details are there moves focus on the next frame.
    MoveMouseAway();
    ClickItem("##entry", 1);
    PressKey(ImGuiKey_UpArrow);     // onto entry 77, whose details are loaded
    PressKey(ImGuiKey_Space);
    for (int round = 0; round < 3; ++round) DrawFrame();
    Check("[G10] T-FOCUS-2: activating an entry with its details loaded moves focus to its main action",
          TabState().browser.selectedModId == 77 && FocusedLabel() == "Install (1 KB)");

    // ---- H: the installed view (B1e-15..35, addenda 1 rules 5 and 6, 2 rules 1 and 3)
    MoveMouseAway();
    ShowView(kViewMine);
    g_standIns.modsOnDisk = { ModFolder("Alpha", true, 3), ModFolder("Beta", false, 1), ModFolder("Gamma") };
    g_config.mods = { ModSetting{ "Alpha", true }, ModSetting{ "Beta", true }, ModSetting{ "Gamma", true } };
    ScanModsFolder();
    g_standIns.gameIsCurrent = true;
    g_standIns.otherBuildCount = 2;
    g_standIns.otherBuildBytes = 3ull << 29;
    g_standIns.tickMs = 100000;
    DrawFrame();
    DrawFrame();
    const bool twoBuilds = Shows("2 builds for other code-mod choices take 1.5 GB");
    g_standIns.otherBuildCount = 1;
    g_standIns.tickMs += 2000;
    DrawFrame();
    Check("[H1] B1e-35: kept builds are shown without any code mod, counted and sized in GB",
          twoBuilds && Shows("1 build for other code-mod choices takes 1.5 GB"));
    int queries = g_standIns.otherBuildsQueries;
    g_standIns.tickMs += 1999;
    DrawFrame();
    DrawFrame();
    const bool quietInside = g_standIns.otherBuildsQueries == queries;
    g_standIns.tickMs += 1;
    DrawFrame();
    Check("[H2] B1e-35: kept builds are looked up again only once two seconds have passed",
          quietInside && g_standIns.otherBuildsQueries == queries + 1);
    g_standIns.removeOtherBuildsError = LongReason("could not delete");
    ClickItem("Delete them");
    DrawFrame();
    Check("[H3] B1e-36, addendum 2 rule 1: a failed delete of kept builds is shown, wrapped to the tab",
          g_standIns.removeOtherBuildsCount == 1 && Shows("Some builds stayed: could not delete") &&
              s_frame.contentRight < 1600.0f);
    // B1e-36: after "Delete them" the count is asked for again at once (not after the two seconds)
    // and the new count shows on the next frame.
    g_standIns.removeOtherBuildsError.clear();
    g_standIns.otherBuildCount = 2;
    g_standIns.tickMs += 5000;
    DrawFrame();
    const bool twoShown = Shows("2 builds for other code-mod choices");
    g_standIns.otherBuildCountAfterRemove = 1;
    queries = g_standIns.otherBuildsQueries;
    ClickItem("Delete them");   // the clock stands still meanwhile
    DrawFrame();
    Check("[H3b] B1e-36: a delete of kept builds asks for their count again at once and shows the new count",
          twoShown && g_standIns.removeOtherBuildsCount == 2 && g_standIns.otherBuildsQueries > queries &&
              Shows("1 build for other code-mod choices takes") && !Shows("Some builds stayed"));
    g_standIns.otherBuildCountAfterRemove = -1;
    g_standIns.otherBuildCount = 0;
    g_standIns.tickMs += 5000;
    DrawFrame();

    Check("[H4] B1e-19: a mod for another release carries the muted marker", Shows("(other release)"));
    {
        const DrawnItem* firstUp = FindItem("earlier", 0);
        const DrawnItem* middleUp = FindItem("earlier", 1);
        const DrawnItem* middleDown = FindItem("later", 1);
        const DrawnItem* lastDown = FindItem("later", 2);
        Check("[H5] B1e-23: move-earlier is disabled on the first entry, move-later on the last, the others not",
              firstUp && middleUp && middleDown && lastDown && firstUp->disabled && lastDown->disabled &&
                  !middleUp->disabled && !middleDown->disabled);
    }
    HoverItem("Title Beta");
    Check("[H6] B1e-20: an entry's help gives title, folder, file count and why it will not load",
          s_frame.help == "Title Beta. Folder \"Beta\", 1 file. Its mod.ini lists releases that leave out the one "
                          "picked now, so it will not load.");
    MoveMouseAway();
    changes = ClickItem("Title Alpha") ? 1 : 0;
    MoveMouseAway();
    Check("[H7] B1e-25, B1e-26: a switch flip is a change and g_config.mods is written at once",
          changes == 1 && SettingsAre({ { "Alpha", false }, { "Beta", true }, { "Gamma", true } }));
    changes = ClickItem("later", 0) ? 1 : 0;
    MoveMouseAway();
    Check("[H8] B1e-23, B1e-26: moving a mod later swaps it with the next and writes the new order",
          changes == 1 && SettingsAre({ { "Beta", true }, { "Alpha", false }, { "Gamma", true } }) &&
              TabState().installedMods.scannedMods[0].folder == "Beta");
    g_config.mods = { ModSetting{ "Alpha", true }, ModSetting{ "Beta", true }, ModSetting{ "Gamma", true } };
    ScanModsFolder();

    s_host = SettingsHost::InGame;
    g_standIns.loadedMods = { ModFolder("Gamma"), ModFolder("Alpha") };
    DrawFrame();
    const bool reorderNoticed = Shows("Restart the game");
    const bool markers = Shows("(on restart)");
    g_standIns.loadedMods = { ModFolder("Alpha"), ModFolder("Gamma") };
    DrawFrame();
    Check("[H9] B1e-15: in game, the restart notice shows when the mods that would load differ in order",
          reorderNoticed && !Shows("Restart the game"));
    s_host = SettingsHost::Launcher;
    DrawFrame();
    Check("[H10] B1e-18, B1e-75: entries carry the restart marker in game only", markers && !Shows("(on restart)"));

    g_standIns.modsOnDisk.push_back(ModFolder("Hook"));
    g_standIns.codeByFolder["Hook"].parts = { "C++ hooks hooks/a.cpp" };
    g_standIns.codeByFolder["Hook"].fingerprint = "fp1";
    g_config.mods.push_back(ModSetting{ "Hook", true });
    ScanModsFolder();
    DrawFrame();
    Check("[H11] B1e-29, B1e-32: a needed build offers the rebuild control with the count of code mods on",
          Shows("Rebuild with code mods") && Shows("(1 on)") && !Shows("already on this PC"));
    Check("[H12] B1e-34: ModsUI_CodeMods lists the folders of the code mods that are on",
          ModsUI_CodeMods() == std::vector<fs::path>{ modsFolder / "Hook" });
    bool badgeIsControl = false;
    for (const DrawnItem& item : s_frame.items) badgeIsControl = badgeIsControl || item.label.rfind("code", 0) == 0;
    const bool badgeShown = Shows("code: not built");
    if (const DrawnItem* hookSwitch = FindItem("Title Hook"))
        HoverPoint(ImVec2(hookSwitch->box.Max.x + 20.0f, hookSwitch->box.GetCenter().y));
    Check("[H13] addendum 1 rule 5: the code badge is plain text with its help while hovered",
          badgeShown && !badgeIsControl && s_frame.help.rfind("Code parts:\n  C++ hooks hooks/a.cpp", 0) == 0);
    MoveMouseAway();

    g_standIns.buildStarts = false;
    TabState().lastOutcome.needsDiscImage = true;
    DrawFrame();   // the pick control moves everything below it
    const int savesBefore = g_standIns.configSaves;
    ClickItem("Rebuild with code mods");
    MoveMouseAway();
    Check("[H14] B1e-32, addendum 3 rule 2: a build that cannot start replaces the message, keeps the flag",
          g_standIns.buildStartCount == 1 && g_standIns.buildStartMods == std::vector<fs::path>{ modsFolder / "Hook" } &&
              g_standIns.configSaves == savesBefore + 1 &&
              TabState().lastOutcome.message == "The build could not start: no compiler" &&
              !TabState().lastOutcome.succeeded && TabState().lastOutcome.needsDiscImage);
    TabState().lastOutcome.needsDiscImage = false;
    g_standIns.buildStarts = true;

    const fs::path existingBuild = g_standIns.libraryFolder / "profile-Hook.fp1.lib";
    {
        std::FILE* buildFile = std::fopen(existingBuild.string().c_str(), "wb");
        if (buildFile) std::fclose(buildFile);
    }
    g_standIns.loadedLibrary = g_standIns.libraryFolder / "plain.lib";
    DrawFrame();
    Check("[H15] B1e-31: a fitting build that is not loaded is offered instead of a rebuild",
          Shows("already on this PC") && FindItem("Restart with that build") && !Shows("Rebuild with code mods"));
    g_standIns.loadedLibrary = g_standIns.libraryFolder / "." / "profile-Hook.fp1.lib";
    DrawFrame();
    Check("[H16] addendum 1 rule 6: the library paths are compared as they come, not normalised",
          Shows("already on this PC"));
    g_standIns.loadedLibrary = existingBuild;
    g_standIns.buildState.ok = false;
    g_standIns.buildState.message = LongReason("clang stopped");
    DrawFrame();
    Check("[H17] B1e-31: the loaded build itself is not offered again", !Shows("already on this PC") && Shows("Rebuild with code mods"));
    Check("[H18] B1e-33, addendum 2 rule 1: the last build failure is shown, wrapped to the tab",
          Shows("The last build failed: clang stopped step0") && s_frame.contentRight < 1600.0f);
    g_standIns.buildState.message.clear();
    g_standIns.buildAvailable = false;
    DrawFrame();
    {
        const DrawnItem* rebuild = FindItem("Rebuild with code mods");
        Check("[H19] B1e-32: when building is not possible the reason shows and the control is disabled",
              Shows("Building is not possible here: the build kit is missing") && rebuild && rebuild->disabled);
    }
    g_standIns.buildAvailable = true;
    g_standIns.buildState.running = true;
    g_standIns.buildState.step = 1;
    g_standIns.buildState.steps = 2;
    g_standIns.buildState.text = "reading";
    g_standIns.otherBuildCount = 2;
    g_standIns.tickMs += 5000;
    DrawFrame();
    Check("[H20] B1e-30, B1e-35: a running build shows its step and hides the kept builds",
          Shows("Step 1 of 2: reading") && !Shows("for other code-mod choices") && !Shows("Rebuild with code mods"));
    g_standIns.buildState.running = false;
    g_standIns.otherBuildCount = 0;
    g_standIns.tickMs += 5000;
    g_standIns.buildStateByFolder["Hook"] = CodeModBuild::BuiltIn;
    DrawFrame();
    const bool builtInQuiet = !Shows("Code mods and the game's build") && Shows("code: ready");
    g_config.mods.back().enabled = false;
    ScanModsFolder();
    DrawFrame();
    Check("[H21] B1e-29: a built-in code mod that is on needs no build; switched off it does",
          builtInQuiet && Shows("Code mods and the game's build") && Shows("(0 on)"));
    s_host = SettingsHost::InGame;
    g_standIns.otherBuildCount = 2;
    g_standIns.tickMs += 5000;
    DrawFrame();
    Check("[H22] B1e-76: in game there is no build group and no kept-builds line",
          !Shows("Code mods and the game's build") && !Shows("for other code-mod choices"));
    s_host = SettingsHost::Launcher;
    g_standIns.otherBuildCount = 0;
    g_standIns.gameIsCurrent = false;

    // T-HELP (B1-fu3 item 5): a clicked control keeps ImGui focus, but gives its help only while the
    // keyboard/controller cursor shows; hover help is unchanged.
    MoveMouseAway();
    DrawFrame();
    const ImVec2 emptySpot(1450.0f, 3850.0f);   // inside the host window, below everything
    ClickItem("Open folder");
    HoverPoint(emptySpot);
    const bool clickedKeepsFocus = FocusedLabel() == "Open folder";
    Check("[H23] T-HELP-1: after a mouse click elsewhere, the clicked control's focus gives no help",
          clickedKeepsFocus && !s_frame.hasHelp);
    PressKey(ImGuiKey_RightArrow);   // onto "Rescan", the cursor now showing
    PressKey(ImGuiKey_LeftArrow);    // back onto "Open folder"
    const bool cursorOnOpen = FocusedLabel() == "Open folder" && ImGui::GetIO().NavVisible;
    const bool openHelp = s_frame.hasHelp && s_frame.help.rfind("Shows the mods folder", 0) == 0;
    HoverItem("Rescan");
    Check("[H24] T-HELP-2: with the cursor showing on a control its help is given; hovering another gives that one's",
          cursorOnOpen && openHelp && s_frame.help.rfind("Reads the mods folder again", 0) == 0);
    // Moving the mouse (no click) ends ImGui's hover-by-navigation but leaves the cursor showing, so the
    // focused control's help must come from the focus test itself.
    PressKey(ImGuiKey_RightArrow);
    PressKey(ImGuiKey_LeftArrow);
    const bool cursorBackOnOpen = FocusedLabel() == "Open folder" && ImGui::GetIO().NavVisible;
    HoverPoint(emptySpot);
    Check("[H25] T-HELP-2: with the cursor still showing after the mouse moved away (no click), the focused "
          "control keeps giving its help",
          cursorBackOnOpen && ImGui::GetIO().NavVisible && FocusedLabel() == "Open folder" && s_frame.hasHelp &&
              s_frame.help.rfind("Shows the mods folder", 0) == 0);
    MoveMouseAway();

    // ---- I: the catalog and details workers (B1e-38, B1e-39, L1, L2)
    WaitForCatalog();
    TabState().catalog = std::make_shared<GameBananaCatalog>();
    InstalledMod secondRecord;
    secondRecord.modId = 2;
    secondRecord.fileId = 1;
    secondRecord.name = "Second";
    g_standIns.installRecords = { secondRecord };
    ScanModsFolder();
    {
        std::lock_guard<std::mutex> guard(g_standIns.lock);
        g_standIns.detailsRequested.clear();
    }
    int lists = g_standIns.listFetchCount;
    StartCatalogLoad();
    WaitForCatalog();
    Check("[I1] B1e-38: a load fetches the list once and details for the install records only",
          g_standIns.listFetchCount == lists + 1 && CatalogStateNow() == CatalogState::Ready &&
              DetailsRequestedFor(2) == 1 && DetailsRequestedFor(3) == 0 && DetailsRequestedFor(77) == 0);
    StartCatalogLoad();
    WaitForCatalog();
    {
        const std::shared_ptr<GameBananaCatalog> catalog = TabState().catalog;
        std::lock_guard<std::mutex> guard(catalog->catalogMutex);
        const GbMod* kept = CatalogModById(*catalog, 2);
        Check("[I2] B1e-38: a reload keeps loaded details and does not fetch them again",
              kept && kept->details && catalog->catalogMods.size() == 3 && DetailsRequestedFor(2) == 1);
    }
    g_standIns.holdListFetch = true;
    g_standIns.releaseHeld = false;
    lists = g_standIns.listFetchCount;
    StartCatalogLoad();
    StartCatalogLoad();
    Pause(100);
    g_standIns.releaseHeld = true;
    WaitForCatalog();
    g_standIns.holdListFetch = false;
    g_standIns.releaseHeld = false;
    Check("[I3] B1e-38: a load while one runs does nothing", g_standIns.listFetchCount == lists + 1);
    g_standIns.listFetchWorks = false;
    ClearLog();
    StartCatalogLoad();
    WaitForCatalog();
    {
        const std::shared_ptr<GameBananaCatalog> catalog = TabState().catalog;
        std::lock_guard<std::mutex> guard(catalog->catalogMutex);
        Check("[I4] B1e-38, L2: a failed load keeps its reason and logs a warning",
              catalog->catalogState == CatalogState::Failed && catalog->lastError == "net down" &&
                  LogHas("2 mods:", "net down"));
    }
    g_standIns.listFetchWorks = true;
    StartCatalogLoad();
    WaitForCatalog();
    // This catalog is new since section G, so mod 3 has no failure from G2 here; the clock is moved
    // on anyway, so the check does not depend on when G2's failures were.
    g_standIns.tickMs += 10000;
    g_standIns.detailsFetchWorks = false;
    auto requestDetails = [](const std::vector<uint64_t>& modIds) {
        {
            const std::shared_ptr<GameBananaCatalog> catalog = TabState().catalog;
            std::lock_guard<std::mutex> guard(catalog->catalogMutex);
            RequestDetailsWhileLocked(catalog, modIds);
        }
        WaitForCatalog();
    };
    requestDetails({ 3, 3, 999 });
    Check("[I5] B1e-39, L1: details are fetched once per ID, unknown IDs skipped, a failure logged with its ID",
          DetailsRequestedFor(3) == 1 && DetailsRequestedFor(999) == 0 && LogHas("2 mods:", "details down", " 3"));
    requestDetails({ 3 });
    const bool heldBack = DetailsRequestedFor(3) == 1;
    g_standIns.tickMs += 5000;
    requestDetails({ 3 });
    Check("[I6] T-DET (every caller): a request outside the details pane also waits 5000 ms after a failure",
          heldBack && DetailsRequestedFor(3) == 2);
    g_standIns.detailsFetchWorks = true;

    // ---- K: buttons that start work while a job runs (B1-fu3 item 7 and round 2 item 4, T-JOB-1)
    g_standIns.gameIsCurrent = true;
    g_standIns.otherBuildCount = 2;
    g_standIns.tickMs += 5000;
    ScanModsFolder();   // with secondRecord: "Look for updates" is offered
    ShowView(kViewMine);
    MoveMouseAway();
    g_standIns.holdInstall = true;
    g_standIns.releaseHeld = false;
    StartInstallJob(cool, newFile);
    for (int round = 0; round < 5000 && !g_standIns.insideInstall; ++round) Pause();
    DrawFrame();
    auto disabledNow = [](const char* label) {
        const DrawnItem* item = FindItem(label);
        return item && item->disabled;
    };
    int listsNow = g_standIns.listFetchCount;
    int deletesNow = g_standIns.removeOtherBuildsCount;
    const bool installedDisabled = disabledNow("Look for updates") && disabledNow("Delete them");
    ClickItem("Look for updates");
    ClickItem("Delete them");
    WaitForCatalog();
    Check("[K1] T-JOB-1: during a job \"Look for updates\" and \"Delete them\" are disabled and do nothing",
          installedDisabled && g_standIns.listFetchCount == listsNow && g_standIns.removeOtherBuildsCount == deletesNow);
    ShowView(kViewBrowse);
    WaitForCatalog();
    DrawFrame();
    const bool reloadDisabled = disabledNow("Reload");
    ClickItem("Reload");
    WaitForCatalog();
    const bool reloadQuiet = g_standIns.listFetchCount == listsNow;
    g_standIns.listFetchWorks = false;
    StartCatalogLoad();   // a failed list, so "Try again" shows
    WaitForCatalog();
    listsNow = g_standIns.listFetchCount;
    DrawFrame();
    const bool tryAgainDisabled = disabledNow("Try again");
    ClickItem("Try again");
    WaitForCatalog();
    Check("[K2] round 2 item 4: during a job \"Reload\" and \"Try again\" are disabled and do nothing",
          reloadDisabled && reloadQuiet && tryAgainDisabled && g_standIns.listFetchCount == listsNow);
    g_standIns.releaseHeld = true;
    FramesUntilJobCollected();
    g_standIns.holdInstall = false;
    g_standIns.releaseHeld = false;
    MoveMouseAway();
    ClickItem("Try again");
    WaitForCatalog();
    const bool tryAgainWorks = g_standIns.listFetchCount == listsNow + 1;
    g_standIns.listFetchWorks = true;
    StartCatalogLoad();
    WaitForCatalog();
    DrawFrame();
    listsNow = g_standIns.listFetchCount;
    ClickItem("Reload");
    WaitForCatalog();
    const bool reloadWorks = g_standIns.listFetchCount == listsNow + 1;
    ShowView(kViewMine);
    MoveMouseAway();
    listsNow = g_standIns.listFetchCount;
    ClickItem("Look for updates");
    WaitForCatalog();
    ClickItem("Delete them");
    Check("[K3] T-JOB-1: with no job running all four start their work again",
          tryAgainWorks && reloadWorks && g_standIns.listFetchCount == listsNow + 1 &&
              g_standIns.removeOtherBuildsCount == deletesNow + 1);
    MoveMouseAway();
    g_standIns.gameIsCurrent = false;
    g_standIns.otherBuildCount = 0;
    g_standIns.installRecords.clear();

    // ---- J: the release's data folder (B1e-60, B1e-78, addendum 3 rule 1)
    ModsUI_SetRelease("", "");
    RunJob(cool, newFile);
    Check("[J1] B1e-60: without a data folder there are no disc files, no image and no image patching",
          g_standIns.installTargets.gameId.empty() && g_standIns.installTargets.discFiles.empty() &&
              g_standIns.installTargets.discImage.empty() && !g_standIns.installTargets.imagePatch);
    const std::string narrowFolder = (root / "caf\xC3\xA9 data").string();
    ModsUI_SetRelease("GAME01", narrowFolder);
    RunJob(cool, newFile);
    g_standIns.imageRefusal = "checked";
    PickDiscImage();
    g_standIns.imageRefusal.clear();
    Check("[J2] addendum 3 rule 1: the data folder is made into a path straight from its narrow string",
          g_standIns.sourceImageAskedFor == fs::path(narrowFolder) &&
              g_standIns.checkedInstallDir == fs::path(narrowFolder));

    std::printf("%d passed, %d failed\n", s_checks - s_failed, s_failed);
    std::fflush(stdout);
    // Take the scratch folder away again so repeated runs leave nothing in the temp folder. A
    // failure here (a file still open somewhere) only leaves the folder behind; it is not a check.
    std::error_code cleanupError;
    fs::remove_all(root, cleanupError);
    if (cleanupError)
        std::printf("note: could not remove %s (%s)\n", root.string().c_str(), cleanupError.message().c_str());
    // Detached workers of the tab may still hold the stand-ins: leave without destructors.
    std::_Exit(s_failed > 100 ? 100 : s_failed);
}
