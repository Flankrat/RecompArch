// SPDX-License-Identifier: GPL-2.0-or-later
// The Mods page of the launcher and the in-game hub (declared in mods_ui.h).
#include "mods_ui.h"
#include "achievements_ui.h"
#include "gecko_ui.h"
#include "ui_image.h"
#include "../config.h"
#include "../game.h"
#include "../log.h"
#include "../cpu/game_build.h"
#include "../cpu/game_dll.h"
#include "../mods/code_mods.h"
#include "../mods/gamebanana.h"
#include "../mods/image_patch.h"
#include "../mods/mod_install.h"
#include "../mods/mods.h"
#include "../net/http.h"
#include "../platform/md5.h"
#include "../platform/platform.h"
#include "../platform/ui.h"
#include <imgui.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace
{

// ---------------------------------------------------------------------------------------------
// Wording that depends on the platform the program is built for

#ifdef _WIN32
constexpr const char* kRemovedFilesDestination = "Its files are moved to the Recycle Bin.";
constexpr const char* kUpdatedFilesDestination = "The files of the version you have now go to the Recycle Bin.";
constexpr const char* kFileBrowserName = "File Explorer";
#else
constexpr const char* kRemovedFilesDestination = "Its files are deleted for good.";
constexpr const char* kUpdatedFilesDestination = "The files of the version you have now are deleted for good.";
constexpr const char* kFileBrowserName = "your file manager";
#endif

const ImVec4 kPositiveColour(0.46f, 0.84f, 0.50f, 1.0f);
const ImVec4 kWarningColour(0.96f, 0.76f, 0.32f, 1.0f);
const ImVec4 kFailureColour(0.95f, 0.46f, 0.42f, 1.0f);

constexpr int kSubViewInstalled = 0;
constexpr int kSubViewBrowser = 1;
constexpr int kSubViewGeckoCodes = 2;
constexpr int kSubViewCount = 3;

constexpr uint64_t kKeptBuildsRefreshMilliseconds = 2000;
// Shortest wait between a failed details fetch of a mod and the next fetch for it.
constexpr uint64_t kDetailsRetryMilliseconds = 5000;
constexpr size_t kSearchTextCapacity = 128;   // 127 bytes plus the terminator
constexpr uint64_t kOneMebibyte = 1ull << 20;
constexpr float kScreenshotHeightLimit = 260.0f;
constexpr float kThumbnailEdge = 48.0f;

enum class SortChoice
{
    RecentlyModified,
    NewestAdded,
    MostViewed,
    NameAlphabetical,
};
constexpr const char* kSortChoiceNames[] = { "Recently changed", "Newest", "Most viewed", "Name" };

// ---------------------------------------------------------------------------------------------
// Text and value helpers

std::string Utf8TextFromPath(const std::filesystem::path& path)
{
    const std::u8string utf8Form = path.u8string();
    return std::string(utf8Form.begin(), utf8Form.end());
}

std::string LowerCaseText(std::string text)
{
    for (char& character : text)
        if (character >= 'A' && character <= 'Z') character = static_cast<char>(character - 'A' + 'a');
    return text;
}

bool TextsEqualIgnoringCase(const std::string& first, const std::string& second)
{
    return first.size() == second.size() && LowerCaseText(first) == LowerCaseText(second);
}

bool TextContainsIgnoringCase(const std::string& haystack, const std::string& lowerNeedle)
{
    return LowerCaseText(haystack).find(lowerNeedle) != std::string::npos;
}

// Decimal units: one-decimal megabytes from a million bytes, whole kilobytes (rounded up) below.
std::string HumanSizeText(uint64_t byteCount)
{
    if (byteCount >= 1000000ull) return std::format("{:.1f} MB", static_cast<double>(byteCount) / 1000000.0);
    return std::format("{} KB", (byteCount + 999ull) / 1000ull);
}

std::string GigabyteText(uint64_t byteCount)
{
    return std::format("{:.1f} GB", static_cast<double>(byteCount) / static_cast<double>(1ull << 30));
}

std::string UtcDateText(int64_t unixSeconds)
{
    if (unixSeconds == 0) return "unknown";
    const std::chrono::sys_seconds moment{ std::chrono::seconds(unixSeconds) };
    const std::chrono::year_month_day calendarDay{ std::chrono::floor<std::chrono::days>(moment) };
    return std::format("{:04}-{:02}-{:02}", static_cast<int>(calendarDay.year()),
                       static_cast<unsigned>(calendarDay.month()), static_cast<unsigned>(calendarDay.day()));
}

// "<file ID>_<file name>" with anything but ASCII letters, digits, '.', '_' and '-' turned into '_'.
std::string DownloadFileNameFor(uint64_t fileId, const std::string& fileName)
{
    std::string safeName = std::format("{}_{}", fileId, fileName);
    for (char& character : safeName)
    {
        const bool keep = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                          (character >= '0' && character <= '9') || character == '.' || character == '_' ||
                          character == '-';
        if (!keep) character = '_';
    }
    return safeName;
}

// Lower-case hex MD5 of a file; empty when it can't be read.
std::string Md5HexOfFile(const std::filesystem::path& file)
{
    uint8_t digest[16] = {};
    if (!Md5_File(file, digest)) return {};
    std::string hexText;
    for (uint8_t digestByte : digest) hexText += std::format("{:02x}", digestByte);
    return hexText;
}

// ---------------------------------------------------------------------------------------------
// State kept for the whole process

enum class CatalogState
{
    NotLoaded,
    Loading,
    Ready,
    Failed,
};

// Shared with the catalog and details workers; every field is guarded by catalogMutex.
struct GameBananaCatalog
{
    std::mutex catalogMutex;
    CatalogState catalogState = CatalogState::NotLoaded;
    std::vector<GbMod> catalogMods;
    std::string lastError;
    std::set<uint64_t> pendingDetailIds;
    std::map<uint64_t, uint64_t> detailFailureTicks;   // mod id -> Platform_TickMs() of its last failed fetch
};

// One download-and-install; the worker owns a share of it. activityLine, isRunning, isFinished
// and jobResult are guarded by jobMutex; transferProgress is atomic on its own.
struct InstallJob
{
    std::mutex jobMutex;
    std::string activityLine;
    HttpProgress transferProgress;
    bool isRunning = true;
    bool isFinished = false;
    InstallResult jobResult;
};

struct LastOutcome
{
    std::string message;
    bool succeeded = false;
    bool needsDiscImage = false;
    // Own copies of what the last started install used, so it can run again unchanged.
    bool hasRepeatCopies = false;
    GbMod repeatModEntry;
    GbFile repeatFileEntry;
};

struct InstalledModsState
{
    std::vector<ModInfo> scannedMods;
    std::vector<InstalledMod> installRecords;
    std::map<std::string, CodeModInfo> codePartInformation;   // by folder name
    bool hasScanned = false;
};

struct ReleaseSelection
{
    std::string gameIdentifier;
    std::string dataFolder;
};

struct BrowserView
{
    uint64_t selectedModId = 0;
    char searchText[kSearchTextCapacity] = {};
    int categoryChoice = 0;   // 0: every category
    int sortChoice = static_cast<int>(SortChoice::RecentlyModified);
    int screenshotIndex = 0;
    int downloadFileIndex = 0;
    int mainActionFocusFrame = -1;   // frame on which an entry was activated, -1 for none
};

struct RemovalRequest
{
    bool isPending = false;
    bool isWholeRecord = false;
    uint64_t recordModId = 0;
    std::string folderName;
    std::string displayName;
    bool popupNeedsOpening = false;
};

struct FlaggedFileConfirmation
{
    bool isPending = false;
    uint64_t flaggedModId = 0;
    uint64_t flaggedFileId = 0;
    std::string flaggedFileName;
    bool popupNeedsOpening = false;
};

struct KeptBuildsSummary
{
    size_t buildCount = 0;
    uint64_t totalBytes = 0;
    uint64_t lastRefreshTick = 0;
    bool refreshForced = true;
    std::string deleteError;
};

struct TestAidSettings
{
    bool environmentRead = false;
    int forcedSubView = -1;
    int forcedDrawsRemaining = 0;
    uint64_t preselectModId = 0;
    uint64_t autoInstallModId = 0;
    bool autoInstallFinished = false;
};

struct ModsTabState
{
    InstalledModsState installedMods;
    ReleaseSelection release;
    std::string frameHelpText;
    std::shared_ptr<GameBananaCatalog> catalog = std::make_shared<GameBananaCatalog>();
    std::shared_ptr<InstallJob> runningJob;
    LastOutcome lastOutcome;
    BrowserView browser;
    int subViewIndex = kSubViewInstalled;
    RemovalRequest removal;
    FlaggedFileConfirmation flaggedConfirmation;
    KeptBuildsSummary keptBuilds;
    TestAidSettings testAids;
    bool setupChangedThisFrame = false;
    SettingsHost hostOfFrame = SettingsHost::Launcher;
};

ModsTabState& TabState()
{
    static ModsTabState tabState;
    return tabState;
}

// Shows text in the caller's help area while the item just drawn is under the mouse, or holds focus
// while the keyboard/controller cursor is on screen. Focus alone is not enough: ImGui leaves focus
// on a control after a mouse click, and that control must not keep the help once the mouse moves
// elsewhere. The plain hover test reports false for an item drawn inside a disabled block, so a
// greyed-out control under the mouse leaves the help area alone.
void OfferHelpForLastItem(const std::string& text)
{
    if (ImGui::IsItemHovered() || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible))
        TabState().frameHelpText = text;
}

// ---------------------------------------------------------------------------------------------
// Scanning and the lists derived from it

std::filesystem::path ModsFolder()
{
    return Mods_MainDir(g_config.modsDir);
}

void ScanModsFolder()
{
    InstalledModsState& installed = TabState().installedMods;
    installed.scannedMods =
        Mods_Scan(Mods_Roots(g_config.modsDir), g_config.mods, TabState().release.gameIdentifier);
    installed.installRecords = ModInstall_Records(ModsFolder());
    installed.codePartInformation.clear();
    for (const ModInfo& modEntry : installed.scannedMods)
        installed.codePartInformation[modEntry.folder] = CodeMods_Scan(modEntry.dir);
    installed.hasScanned = true;
}

void EnsureScanned()
{
    if (!TabState().installedMods.hasScanned) ScanModsFolder();
}

bool ModIsOn(const ModInfo& modEntry)
{
    return modEntry.enabled && modEntry.forRelease;
}

const CodeModInfo* CodePartInformationOf(const std::string& folder)
{
    const auto& lookup = TabState().installedMods.codePartInformation;
    const auto found = lookup.find(folder);
    return found == lookup.end() ? nullptr : &found->second;
}

struct CodeModOnSet
{
    std::vector<std::filesystem::path> folderPaths;
    std::vector<std::pair<std::string, std::string>> folderFingerprints;
};

CodeModOnSet CollectCodeModOnSet()
{
    CodeModOnSet onSet;
    for (const ModInfo& modEntry : TabState().installedMods.scannedMods)
    {
        const CodeModInfo* codeParts = CodePartInformationOf(modEntry.folder);
        if (!codeParts || !codeParts->HasCode() || !ModIsOn(modEntry)) continue;
        onSet.folderPaths.push_back(modEntry.dir);
        onSet.folderFingerprints.emplace_back(modEntry.folder, codeParts->fingerprint);
    }
    return onSet;
}

void StoreScannedSettings()
{
    g_config.mods = Mods_Settings(TabState().installedMods.scannedMods);
}

bool RecordListingFolder(const std::string& folder)
{
    for (const InstalledMod& record : TabState().installedMods.installRecords)
        for (const std::string& recordFolder : record.mods)
            if (TextsEqualIgnoringCase(recordFolder, folder)) return true;
    return false;
}

const InstalledMod* RecordForFolder(const std::string& folder)
{
    for (const InstalledMod& record : TabState().installedMods.installRecords)
        for (const std::string& recordFolder : record.mods)
            if (TextsEqualIgnoringCase(recordFolder, folder)) return &record;
    return nullptr;
}

const InstalledMod* RecordByModId(uint64_t modId)
{
    for (const InstalledMod& record : TabState().installedMods.installRecords)
        if (record.modId == modId) return &record;
    return nullptr;
}

// ---------------------------------------------------------------------------------------------
// GameBanana catalog (callers hold catalogMutex where noted)

GbMod* CatalogModById(GameBananaCatalog& catalog, uint64_t modId)
{
    for (GbMod& modEntry : catalog.catalogMods)
        if (modEntry.id == modId) return &modEntry;
    return nullptr;
}

const GbFile* NewestFileOf(const GbMod& modEntry)
{
    for (const GbFile& fileEntry : modEntry.files)
        if (!fileEntry.archived) return &fileEntry;
    return modEntry.files.empty() ? nullptr : &modEntry.files.front();
}

bool UpdateIsAvailable(const InstalledMod& record, const GbMod& modEntry)
{
    if (!modEntry.details) return false;
    const GbFile* newestFile = NewestFileOf(modEntry);
    return newestFile && newestFile->id != record.fileId && newestFile->added > record.fileAdded;
}

std::vector<const GbFile*> OfferedFilesOf(const GbMod& modEntry)
{
    std::vector<const GbFile*> offeredFiles;
    for (const GbFile& fileEntry : modEntry.files)
        if (!fileEntry.archived) offeredFiles.push_back(&fileEntry);
    if (offeredFiles.empty())
        for (const GbFile& fileEntry : modEntry.files) offeredFiles.push_back(&fileEntry);
    return offeredFiles;
}

void RunDetailsWorker(std::shared_ptr<GameBananaCatalog> catalog, std::vector<GbMod> modCopies)
{
    for (GbMod& modCopy : modCopies)
    {
        std::string fetchError;
        const bool fetched = Gb_FetchDetails(modCopy, fetchError);
        std::lock_guard<std::mutex> catalogLock(catalog->catalogMutex);
        catalog->pendingDetailIds.erase(modCopy.id);
        if (!fetched)
        {
            LOG_WARN("mods: no details for GameBanana mod {}: {}", modCopy.id, fetchError);
            catalog->detailFailureTicks[modCopy.id] = Platform_TickMs();
            continue;
        }
        catalog->detailFailureTicks.erase(modCopy.id);
        if (GbMod* catalogEntry = CatalogModById(*catalog, modCopy.id)) *catalogEntry = std::move(modCopy);
    }
}

// Caller holds catalogMutex. True while the mod's last details fetch failed less than
// kDetailsRetryMilliseconds ago: no new fetch for it starts until then.
bool DetailsRetryWaitingWhileLocked(const GameBananaCatalog& catalog, uint64_t modId)
{
    const auto failure = catalog.detailFailureTicks.find(modId);
    return failure != catalog.detailFailureTicks.end() && Platform_TickMs() - failure->second < kDetailsRetryMilliseconds;
}

// Caller holds catalogMutex. Mods with details, with a fetch underway, or still in the wait after
// a failed fetch are skipped.
void RequestDetailsWhileLocked(const std::shared_ptr<GameBananaCatalog>& catalog, const std::vector<uint64_t>& modIds)
{
    std::vector<GbMod> modCopies;
    for (uint64_t modId : modIds)
    {
        const GbMod* catalogEntry = CatalogModById(*catalog, modId);
        if (!catalogEntry || catalogEntry->details || catalog->pendingDetailIds.count(modId) ||
            DetailsRetryWaitingWhileLocked(*catalog, modId))
            continue;
        catalog->pendingDetailIds.insert(modId);
        modCopies.push_back(*catalogEntry);
    }
    if (modCopies.empty()) return;
    std::thread(RunDetailsWorker, catalog, std::move(modCopies)).detach();
}

void RunCatalogWorker(std::shared_ptr<GameBananaCatalog> catalog, std::vector<uint64_t> recordModIds)
{
    std::vector<GbMod> fetchedMods;
    std::string fetchError;
    const bool fetched = Gb_FetchList(fetchedMods, fetchError);
    std::lock_guard<std::mutex> catalogLock(catalog->catalogMutex);
    if (!fetched)
    {
        catalog->catalogState = CatalogState::Failed;
        catalog->lastError = fetchError;
        LOG_WARN("mods: the GameBanana mod list could not be fetched: {}", fetchError);
        return;
    }
    for (GbMod& fetchedEntry : fetchedMods)
    {
        GbMod* previousEntry = CatalogModById(*catalog, fetchedEntry.id);
        if (previousEntry && previousEntry->details) fetchedEntry = *previousEntry;
    }
    catalog->catalogMods = std::move(fetchedMods);
    catalog->catalogState = CatalogState::Ready;
    RequestDetailsWhileLocked(catalog, recordModIds);
}

void StartCatalogLoad()
{
    std::shared_ptr<GameBananaCatalog> catalog = TabState().catalog;
    {
        std::lock_guard<std::mutex> catalogLock(catalog->catalogMutex);
        if (catalog->catalogState == CatalogState::Loading) return;
        catalog->catalogState = CatalogState::Loading;
        catalog->lastError.clear();
    }
    std::vector<uint64_t> recordModIds;
    for (const InstalledMod& record : TabState().installedMods.installRecords) recordModIds.push_back(record.modId);
    std::thread(RunCatalogWorker, catalog, std::move(recordModIds)).detach();
}

// ---------------------------------------------------------------------------------------------
// Install jobs and removals

// For a job, status lines go to that job's activity line; removals pass no job.
InstallTargets BuildInstallTargets(const std::shared_ptr<InstallJob>& job)
{
    const ReleaseSelection& release = TabState().release;
    const std::filesystem::path modsFolder = ModsFolder();
    InstallTargets targets;
    targets.modsDir = modsFolder;
    targets.texturesDir = ModInstall_TexturesDir(g_config.texturePackDir);
    targets.gameId = release.gameIdentifier;
    if (!release.dataFolder.empty())
    {
        // Taken as the narrow string it is, the same way the launcher reads it; no UTF-8 step.
        const std::filesystem::path dataFolder(release.dataFolder);
        const std::filesystem::path discImage = ImagePatch_SourceImage(dataFolder);
        const std::filesystem::path workFolder = modsFolder / ".image_patch";
        targets.discFiles = ModInstall_DiscFiles(dataFolder);
        targets.discImage = discImage;
        targets.imagePatch = [discImage, dataFolder, workFolder](const std::vector<ImagePatchJob>& patchJobs,
                                                                 std::atomic<bool>* cancelFlag,
                                                                 const ImagePatchStatus& statusReport) {
            return ImagePatch_Convert(discImage, dataFolder, workFolder, patchJobs, cancelFlag, statusReport);
        };
    }
    if (job)
    {
        std::weak_ptr<InstallJob> jobReference = job;
        targets.status = [jobReference](const std::string& statusLine) {
            if (std::shared_ptr<InstallJob> liveJob = jobReference.lock())
            {
                std::lock_guard<std::mutex> jobLock(liveJob->jobMutex);
                liveJob->activityLine = statusLine;
            }
        };
    }
    return targets;
}

InstallSource BuildInstallSource(const GbMod& modEntry, const GbFile& fileEntry)
{
    InstallSource source;
    source.modId = modEntry.id;
    source.fileId = fileEntry.id;
    source.name = modEntry.name;
    source.author = modEntry.author;
    source.version = fileEntry.version.empty() ? modEntry.version : fileEntry.version;
    source.fileName = fileEntry.name;
    source.fileAdded = fileEntry.added;
    return source;
}

struct InstallRequest
{
    std::string downloadUrl;
    uint64_t listedSize = 0;
    std::string expectedMd5;
    std::string modName;
    std::string fileName;
    InstallSource source;
    InstallTargets targets;
};

InstallResult FailedResult(std::string message)
{
    InstallResult failure;
    failure.ok = false;
    failure.message = std::move(message);
    return failure;
}

void RunInstallWorker(std::shared_ptr<InstallJob> job, InstallRequest request)
{
    InstallResult outcome;
    std::filesystem::path downloadFolder;
    std::filesystem::path downloadedFile;
    try
    {
        downloadFolder = request.targets.modsDir / ".download";
        std::error_code folderError;
        std::filesystem::create_directories(downloadFolder, folderError);
        downloadedFile = downloadFolder / DownloadFileNameFor(request.source.fileId, request.fileName);

        uint64_t sizeLimit = kHttpMaxDownload;
        if (request.listedSize > 0) sizeLimit = std::min(kHttpMaxDownload, request.listedSize * 2 + kOneMebibyte);

        std::string downloadError;
        if (!Http_Download(request.downloadUrl, downloadedFile, downloadError, &job->transferProgress, sizeLimit))
        {
            outcome = FailedResult(std::format("Could not download {}: {}", request.modName, downloadError));
        }
        else if (request.expectedMd5.size() == 32 &&
                 !TextsEqualIgnoringCase(Md5HexOfFile(downloadedFile), request.expectedMd5))
        {
            outcome = FailedResult(std::format(
                "The download of {} came out damaged (its checksum is wrong). Please try once more.", request.modName));
        }
        else
        {
            {
                std::lock_guard<std::mutex> jobLock(job->jobMutex);
                job->activityLine = std::format("Setting up {}...", request.modName);
            }
            try
            {
                outcome = ModInstall_Archive(downloadedFile, request.source, request.targets,
                                             &job->transferProgress.cancel);
            }
            catch (const std::bad_alloc&)
            {
                outcome = FailedResult(std::format("Setting up {} used up all available memory.", request.modName));
            }
            catch (const std::exception& problem)
            {
                outcome = FailedResult(std::format("Setting up {} stopped with an error: {}", request.modName, problem.what()));
            }
            catch (...)
            {
                outcome = FailedResult(std::format("Setting up {} stopped with an unknown error.", request.modName));
            }
        }
    }
    catch (const std::bad_alloc&)
    {
        outcome = FailedResult("The download ran out of memory.");
    }
    catch (const std::exception& problem)
    {
        outcome = FailedResult(std::string("The download stopped with an error: ") + problem.what());
    }
    catch (...)
    {
        outcome = FailedResult("The download stopped with an unknown error.");
    }

    try
    {
        std::error_code cleanupError;
        if (!downloadedFile.empty()) std::filesystem::remove(downloadedFile, cleanupError);
        if (!downloadFolder.empty() && std::filesystem::is_empty(downloadFolder, cleanupError) && !cleanupError)
            std::filesystem::remove(downloadFolder, cleanupError);
    }
    catch (...)
    {
    }

    std::lock_guard<std::mutex> jobLock(job->jobMutex);
    job->jobResult = std::move(outcome);
    job->isRunning = false;
    job->isFinished = true;
}

// Starts downloading and installing one file of a catalog mod, unless a job already runs.
void StartInstallJob(const GbMod& modEntry, const GbFile& fileEntry)
{
    ModsTabState& tabState = TabState();
    if (tabState.runningJob) return;
    tabState.lastOutcome.needsDiscImage = false;

    auto job = std::make_shared<InstallJob>();
    job->activityLine = std::format("Downloading {} ({})...", modEntry.name, fileEntry.name);

    InstallRequest request;
    request.downloadUrl = fileEntry.url;
    request.listedSize = fileEntry.size;
    request.expectedMd5 = fileEntry.md5;
    request.modName = modEntry.name;
    request.fileName = fileEntry.name;
    request.source = BuildInstallSource(modEntry, fileEntry);
    request.targets = BuildInstallTargets(job);

    LOG_INFO("mods: fetching {} from GameBanana, file {} ({} bytes listed)", modEntry.name, fileEntry.name,
             fileEntry.size);
    tabState.runningJob = job;
    std::thread(RunInstallWorker, job, std::move(request)).detach();
    tabState.lastOutcome.repeatModEntry = modEntry;
    tabState.lastOutcome.repeatFileEntry = fileEntry;
    tabState.lastOutcome.hasRepeatCopies = true;
}

std::string OutcomeTextFrom(const InstallResult& result)
{
    std::string combined = result.message;
    for (const std::string& note : result.notes) combined += "\n" + note;
    return combined;
}

// Puts a new message in the status area. The needs-disc-image flag is deliberately not touched
// here: only a job starting or a finished job being collected decides it.
void ReplaceOutcomeMessage(std::string newMessage, bool succeeded)
{
    LastOutcome& lastOutcome = TabState().lastOutcome;
    lastOutcome.message = std::move(newMessage);
    lastOutcome.succeeded = succeeded;
}

// Takes the result of a finished job; true when it installed something.
bool CollectFinishedJob()
{
    ModsTabState& tabState = TabState();
    if (!tabState.runningJob) return false;
    InstallResult result;
    {
        std::lock_guard<std::mutex> jobLock(tabState.runningJob->jobMutex);
        if (!tabState.runningJob->isFinished) return false;
        result = std::move(tabState.runningJob->jobResult);
    }
    tabState.runningJob.reset();

    ReplaceOutcomeMessage(OutcomeTextFrom(result), result.ok);
    tabState.lastOutcome.needsDiscImage = result.needsImage;
    if (!result.ok) return false;

    // Several variants: the first one loads ahead of the others, which stay installed but switched off.
    Mods_PlaceInstalledVariants(g_config.mods, result.modFolders);
    ScanModsFolder();
    StoreScannedSettings();
    return true;
}

void RequestRemovalOfFolder(const std::string& folder, const std::string& displayName)
{
    RemovalRequest& removal = TabState().removal;
    removal = RemovalRequest{};
    removal.isPending = true;
    removal.folderName = folder;
    removal.displayName = displayName;
    removal.popupNeedsOpening = true;
}

void RequestRemovalOfRecord(uint64_t modId, const std::string& displayName)
{
    RemovalRequest& removal = TabState().removal;
    removal = RemovalRequest{};
    removal.isPending = true;
    removal.isWholeRecord = true;
    removal.recordModId = modId;
    removal.displayName = displayName;
    removal.popupNeedsOpening = true;
}

void CarryOutRemoval()
{
    ModsTabState& tabState = TabState();
    const RemovalRequest request = tabState.removal;
    tabState.removal = RemovalRequest{};
    const InstallTargets targets = BuildInstallTargets(nullptr);
    std::string removalMessage;
    const bool removed = request.isWholeRecord
                             ? ModInstall_Remove(targets, request.recordModId, removalMessage)
                             : ModInstall_RemoveFolder(targets, request.folderName, removalMessage);
    ReplaceOutcomeMessage(removalMessage, removed);
    // A failed removal only shows its message: the saved setup is not rewritten and the frame does
    // not report a change. The tab's own view is still read again, since a partial removal can have
    // taken some folders (and the install list entry) away.
    ScanModsFolder();
    if (!removed) return;
    StoreScannedSettings();
    tabState.setupChangedThisFrame = true;
}

// After the disc image was accepted: the last install again, from the tab's own copies.
void ReinstallAfterDiscImage()
{
    const LastOutcome& lastOutcome = TabState().lastOutcome;
    if (!lastOutcome.hasRepeatCopies) return;
    const GbMod keptModEntry = lastOutcome.repeatModEntry;
    const GbFile keptFileEntry = lastOutcome.repeatFileEntry;
    StartInstallJob(keptModEntry, keptFileEntry);
}

void PickDiscImage()
{
    std::filesystem::path chosenImage;
    if (!Dialog_PickDiscImage(chosenImage)) return;
    ModsTabState& tabState = TabState();
    const std::filesystem::path dataFolder(tabState.release.dataFolder);
    const std::string refusalReason =
        ImagePatch_SetSourceImage(dataFolder, chosenImage, tabState.release.gameIdentifier);
    if (refusalReason.empty())
    {
        ReinstallAfterDiscImage();
        return;
    }
    // A refused image is a failed outcome, so the reason shows in the failure colour whatever came before.
    ReplaceOutcomeMessage(refusalReason, false);
}

// ---------------------------------------------------------------------------------------------
// Drawing: status area and dialogs

void DrawStatusArea()
{
    ModsTabState& tabState = TabState();
    if (tabState.runningJob)
    {
        InstallJob& job = *tabState.runningJob;
        std::string activityLine;
        {
            std::lock_guard<std::mutex> jobLock(job.jobMutex);
            activityLine = job.activityLine;
        }
        const uint64_t receivedBytes = job.transferProgress.done.load();
        const uint64_t expectedBytes = job.transferProgress.total.load();
        const float fillFraction =
            expectedBytes > 0 ? static_cast<float>(static_cast<double>(receivedBytes) / static_cast<double>(expectedBytes))
                              : 0.0f;
        const std::string caption = expectedBytes > 0
                                        ? std::format("{} of {}", HumanSizeText(receivedBytes), HumanSizeText(expectedBytes))
                                        : HumanSizeText(receivedBytes);
        ImGui::TextUnformatted(activityLine.c_str());
        const float cancelWidth = ImGui::CalcTextSize("Stop").x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::ProgressBar(std::clamp(fillFraction, 0.0f, 1.0f),
                           ImVec2(-(cancelWidth + ImGui::GetStyle().ItemSpacing.x), 0.0f), caption.c_str());
        ImGui::SameLine();
        if (ImGui::Button("Stop")) job.transferProgress.cancel = true;
        OfferHelpForLastItem("Stops this download or install. Nothing half-finished is kept.");
        ImGui::Separator();
        return;
    }
    const LastOutcome& outcome = tabState.lastOutcome;
    if (outcome.message.empty()) return;
    ImGui::PushStyleColor(ImGuiCol_Text, outcome.succeeded ? kPositiveColour : kFailureColour);
    ImGui::TextWrapped("%s", outcome.message.c_str());
    ImGui::PopStyleColor();
    if (outcome.needsDiscImage)
    {
        if (ImGui::Button("Pick the game's disc image...")) PickDiscImage();
        OfferHelpForLastItem("This mod patches the whole disc. Point to the image this game was installed from, "
                             "then the install runs again.");
    }
    ImGui::Separator();
}

void CentreNextPopup()
{
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
}

void DrawRemovalDialog()
{
    ModsTabState& tabState = TabState();
    constexpr const char* kPopupName = "Remove mod###mods_removal";
    if (tabState.removal.popupNeedsOpening)
    {
        ImGui::OpenPopup(kPopupName);
        tabState.removal.popupNeedsOpening = false;
    }
    CentreNextPopup();
    if (!ImGui::BeginPopupModal(kPopupName, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::Text("Take away \"%s\"?", tabState.removal.displayName.c_str());
    ImGui::TextUnformatted(kRemovedFilesDestination);
    ImGui::Spacing();
    bool closeDialog = false;
    if (ImGui::Button("Remove"))
    {
        CarryOutRemoval();
        closeDialog = true;
    }
    ImGui::SameLine();
    // Only the two buttons end this dialog: a modal popup ignores Escape.
    if (ImGui::Button("Keep it"))
    {
        tabState.removal = RemovalRequest{};
        closeDialog = true;
    }
    if (closeDialog) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void DrawFlaggedFileDialog()
{
    ModsTabState& tabState = TabState();
    FlaggedFileConfirmation& confirmation = tabState.flaggedConfirmation;
    constexpr const char* kPopupName = "Flagged file###mods_flagged";
    if (confirmation.popupNeedsOpening)
    {
        ImGui::OpenPopup(kPopupName);
        confirmation.popupNeedsOpening = false;
    }
    CentreNextPopup();
    if (!ImGui::BeginPopupModal(kPopupName, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::Text("GameBanana's scan raised a warning about \"%s\".", confirmation.flaggedFileName.c_str());
    ImGui::TextUnformatted("Go ahead only if you know and trust whoever made it.");
    ImGui::Spacing();
    bool closeDialog = false;
    if (ImGui::Button("Install anyway"))
    {
        std::shared_ptr<GameBananaCatalog> catalog = tabState.catalog;
        std::lock_guard<std::mutex> catalogLock(catalog->catalogMutex);
        if (const GbMod* modEntry = CatalogModById(*catalog, confirmation.flaggedModId))
            for (const GbFile& fileEntry : modEntry->files)
                if (fileEntry.id == confirmation.flaggedFileId)
                {
                    StartInstallJob(*modEntry, fileEntry);
                    break;
                }
        closeDialog = true;
    }
    ImGui::SameLine();
    // As with the removal dialog, nothing but these buttons dismisses it.
    if (ImGui::Button("Cancel")) closeDialog = true;
    if (closeDialog)
    {
        confirmation = FlaggedFileConfirmation{};
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// ---------------------------------------------------------------------------------------------
// Drawing: installed mods

void DrawFolderInformation()
{
    const std::filesystem::path modsFolder = ModsFolder();
    ImGui::TextWrapped("Mods live in %s. They are read from there at start-up; the installed game files are "
                       "never changed.",
                       Utf8TextFromPath(modsFolder).c_str());
    if (ImGui::Button("Open folder"))
    {
        std::error_code creationError;
        std::filesystem::create_directories(modsFolder, creationError);
        Shell_OpenFolder(modsFolder);
    }
    OfferHelpForLastItem(std::format("Shows the mods folder in {}. It is made first if it is not there yet.",
                                     kFileBrowserName));
    ImGui::SameLine();
    if (ImGui::Button("Rescan")) ScanModsFolder();
    OfferHelpForLastItem("Reads the mods folder again, so folders you added or deleted yourself show up.");
    if (!TabState().installedMods.installRecords.empty())
    {
        ImGui::SameLine();
        // Like the other buttons that start work, unavailable while a download or install runs.
        ImGui::BeginDisabled(TabState().runningJob != nullptr);
        if (ImGui::Button("Look for updates")) StartCatalogLoad();
        ImGui::EndDisabled();
        OfferHelpForLastItem("Asks GameBanana whether the mods you installed from it have newer files.");
    }
}

void DrawRestartNotice()
{
    std::vector<std::string> wantedFolders;
    for (const ModInfo& modEntry : TabState().installedMods.scannedMods)
        if (ModIsOn(modEntry)) wantedFolders.push_back(modEntry.folder);
    std::vector<std::string> loadedFolders;
    for (const ModInfo& modEntry : Mods_Loaded())
        if (ModIsOn(modEntry)) loadedFolders.push_back(modEntry.folder);
    if (wantedFolders != loadedFolders)
        ImGui::TextColored(kWarningColour, "Restart the game to play with the changed mod setup.");
}

std::string EntryHelpText(const ModInfo& modEntry)
{
    std::string helpText = modEntry.title + ".";
    if (!modEntry.description.empty()) helpText += " " + modEntry.description;
    helpText += std::format(" Folder \"{}\", {} file{}", modEntry.folder, modEntry.fileCount,
                            modEntry.fileCount == 1 ? "" : "s");
    helpText += RecordListingFolder(modEntry.folder) ? ", installed from GameBanana." : ".";
    if (!modEntry.forRelease)
        helpText += " Its mod.ini lists releases that leave out the one picked now, so it will not load.";
    return helpText;
}

std::string CodeBadgeHelpText(const CodeModInfo& codeParts, CodeModBuild buildState)
{
    std::string helpText = "Code parts:";
    for (const std::string& part : codeParts.parts) helpText += "\n  " + part;
    for (const std::string& unsupportedFile : codeParts.unsupported)
        helpText += "\n  " + unsupportedFile + " (not usable yet)";
    if (buildState == CodeModBuild::BuiltIn)
        helpText += "\nThis program already holds the mod's current code.";
    else if (buildState == CodeModBuild::Outdated)
        helpText += "\nOlder code: the last game build predates this mod's current code, so a rebuild is "
                    "needed (control further down). Replacement files and Gecko codes are unaffected.";
    else
        helpText += "\nNot built: no game build contains this code yet, so a rebuild is needed (control "
                    "further down). Replacement files and Gecko codes are unaffected.";
    return helpText;
}

void DrawCodeBadge(const ModInfo& modEntry, const CodeModInfo& codeParts)
{
    const CodeModBuild buildState = CodeMods_BuildState(modEntry.folder, codeParts);
    const char* kindWord = std::string(codeParts.Kind()) == "hybrid" ? "code + files" : "code";
    const char* stateWord = buildState == CodeModBuild::BuiltIn    ? "ready"
                            : buildState == CodeModBuild::Outdated ? "rebuild due"
                                                                   : "not built";
    const ImVec4 badgeColour = buildState == CodeModBuild::BuiltIn ? kPositiveColour : kWarningColour;
    // Plain coloured text: no frame and no navigation stop, help comes from hovering it.
    ImGui::TextColored(badgeColour, "%s: %s", kindWord, stateWord);
    OfferHelpForLastItem(CodeBadgeHelpText(codeParts, buildState));
}

struct PendingMove
{
    int fromIndex = -1;
    int toIndex = -1;
};

// One mod of the list. Caller holds the catalog lock (update offers read it).
void DrawModEntry(ModInfo& modEntry, int entryIndex, int entryCount, PendingMove& pendingMove,
                  GameBananaCatalog& catalog)
{
    ModsTabState& tabState = TabState();
    const bool jobExists = tabState.runningJob != nullptr;
    ImGui::PushID(modEntry.folder.c_str());

    ImGui::BeginDisabled(entryIndex == 0);
    if (ImGui::ArrowButton("earlier", ImGuiDir_Up)) pendingMove = PendingMove{ entryIndex, entryIndex - 1 };
    ImGui::EndDisabled();
    OfferHelpForLastItem("Moves this mod up the load order, so it wins over more of the other mods.");
    ImGui::SameLine();
    ImGui::BeginDisabled(entryIndex + 1 >= entryCount);
    if (ImGui::ArrowButton("later", ImGuiDir_Down)) pendingMove = PendingMove{ entryIndex, entryIndex + 1 };
    ImGui::EndDisabled();
    OfferHelpForLastItem("Moves this mod down the load order, so mods above it win where both change a file.");
    ImGui::SameLine();

    const std::string switchLabel = modEntry.title + "##switch";
    if (ImGui::Checkbox(switchLabel.c_str(), &modEntry.enabled)) tabState.setupChangedThisFrame = true;
    OfferHelpForLastItem(EntryHelpText(modEntry));
    if (tabState.hostOfFrame == SettingsHost::InGame)
    {
        ImGui::SameLine();
        ImGui::TextDisabled("(on restart)");
    }
    if (!modEntry.forRelease)
    {
        ImGui::SameLine();
        ImGui::TextDisabled("(other release)");
    }
    if (const CodeModInfo* codeParts = CodePartInformationOf(modEntry.folder); codeParts && codeParts->HasCode())
    {
        ImGui::SameLine();
        DrawCodeBadge(modEntry, *codeParts);
    }

    // Second line: author, then version or update offer, then removal.
    ImGui::Indent(ImGui::GetFrameHeight() * 2.0f + ImGui::GetStyle().ItemSpacing.x * 2.0f);
    ImGui::TextDisabled("%s", modEntry.author.empty() ? "author not given" : ("by " + modEntry.author).c_str());
    ImGui::SameLine();

    const GbMod* updatableMod = nullptr;
    const GbFile* newestFile = nullptr;
    if (const InstalledMod* record = RecordForFolder(modEntry.folder))
        if (const GbMod* catalogEntry = CatalogModById(catalog, record->modId);
            catalogEntry && UpdateIsAvailable(*record, *catalogEntry))
        {
            updatableMod = catalogEntry;
            newestFile = NewestFileOf(*catalogEntry);
        }
    if (updatableMod && newestFile)
    {
        const std::string updateLabel =
            newestFile->version.empty() ? std::string("Update") : std::format("Update to {}", newestFile->version);
        ImGui::BeginDisabled(jobExists);
        if (ImGui::SmallButton(updateLabel.c_str())) StartInstallJob(*updatableMod, *newestFile);
        ImGui::EndDisabled();
        OfferHelpForLastItem(std::format("Installs {} from {}, uploaded {}, in place of the current one. {}",
                                         newestFile->name, updatableMod->name, UtcDateText(newestFile->added),
                                         kUpdatedFilesDestination));
    }
    else
    {
        ImGui::TextDisabled("%s", modEntry.version.empty() ? "no version" : modEntry.version.c_str());
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(jobExists);
    if (ImGui::SmallButton("Remove")) RequestRemovalOfFolder(modEntry.folder, modEntry.title);
    ImGui::EndDisabled();
    OfferHelpForLastItem(std::string("Takes this mod folder away after you confirm. ") + kRemovedFilesDestination);
    ImGui::Unindent(ImGui::GetFrameHeight() * 2.0f + ImGui::GetStyle().ItemSpacing.x * 2.0f);

    ImGui::PopID();
}

void DrawTexturePackGroup()
{
    const ModsTabState& tabState = TabState();
    bool headingDrawn = false;
    for (const InstalledMod& record : tabState.installedMods.installRecords)
    {
        if (record.textures.empty() || !record.mods.empty()) continue;
        if (!headingDrawn)
        {
            ImGui::SeparatorText("Texture packs from GameBanana");
            headingDrawn = true;
        }
        ImGui::PushID(std::to_string(record.modId).c_str());
        ImGui::TextUnformatted(record.name.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s", record.textures.front().c_str());
        ImGui::SameLine();
        ImGui::BeginDisabled(tabState.runningJob != nullptr);
        if (ImGui::SmallButton("Remove")) RequestRemovalOfRecord(record.modId, record.name);
        ImGui::EndDisabled();
        OfferHelpForLastItem(std::string("Takes this texture pack away after you confirm. ") + kRemovedFilesDestination);
        ImGui::PopID();
    }
}

bool CodeBuildIsNeeded()
{
    for (const ModInfo& modEntry : TabState().installedMods.scannedMods)
    {
        const CodeModInfo* codeParts = CodePartInformationOf(modEntry.folder);
        if (!codeParts || !codeParts->HasCode()) continue;
        const CodeModBuild buildState = CodeMods_BuildState(modEntry.folder, *codeParts);
        if (ModIsOn(modEntry) ? buildState != CodeModBuild::BuiltIn : buildState != CodeModBuild::Missing)
            return true;
    }
    return false;
}

void DrawCodeBuildGroup()
{
    if (!CodeBuildIsNeeded()) return;
    ModsTabState& tabState = TabState();
    const bool jobExists = tabState.runningJob != nullptr;
    ImGui::SeparatorText("Code mods and the game's build");

    const GameBuildState buildState = GameBuild_Peek();
    if (buildState.running)
    {
        ImGui::Text("Step %d of %d: %s", buildState.step, buildState.steps, buildState.text.c_str());
        if (buildState.total > 0)
        {
            ImGui::SameLine();
            ImGui::TextDisabled("(%u of %u files)", buildState.done, buildState.total);
        }
        const float cancelWidth = ImGui::CalcTextSize("Stop build").x + ImGui::GetStyle().FramePadding.x * 2.0f;
        const ImVec2 barSize(-(cancelWidth + ImGui::GetStyle().ItemSpacing.x), 0.0f);
        if (buildState.total > 0)
            ImGui::ProgressBar(static_cast<float>(buildState.done) / static_cast<float>(buildState.total), barSize);
        else
            ImGui::ProgressBar(-1.0f * static_cast<float>(ImGui::GetTime()), barSize, "");
        ImGui::SameLine();
        if (ImGui::Button("Stop build")) GameBuild_Cancel();
        OfferHelpForLastItem("Stops building the game's code. The build in use now stays as it is.");
        return;
    }

    const CodeModOnSet onSet = CollectCodeModOnSet();
    const size_t onCount = onSet.folderPaths.size();
    const GameInfo* currentGame = Game_Current();
    if (currentGame)
    {
        const std::filesystem::path matchingBuild =
            GameDll_PathFor(*currentGame, CodeMods_ProfileIdOf(onSet.folderFingerprints));
        std::error_code existenceError;
        const bool buildExists = std::filesystem::exists(matchingBuild, existenceError);
        if (buildExists && matchingBuild != GameDll_LoadedPath())
        {
            ImGui::TextWrapped("A build that fits your code-mod choices (%zu on) is already on this PC.", onCount);
            const char* switchLabel = onCount == 0 ? "Restart with the plain game's build" : "Restart with that build";
            ImGui::BeginDisabled(jobExists);
            if (ImGui::Button(switchLabel))
            {
                StoreScannedSettings();
                Config_Save();
                LOG_INFO("mods: restarting on the existing build {}", Utf8TextFromPath(matchingBuild.filename()));
                Platform_Restart(false, false);
            }
            ImGui::EndDisabled();
            OfferHelpForLastItem("No rebuild is needed: the launcher saves your mod setup and opens again on that build.");
            return;
        }
    }

    std::string unavailableReason;
    const bool buildPossible = GameBuild_Available(unavailableReason);
    if (buildPossible)
        ImGui::TextWrapped("The game's code in use does not match your code-mod choices (%zu on).", onCount);
    else
        ImGui::TextWrapped("Building is not possible here: %s", unavailableReason.c_str());
    ImGui::BeginDisabled(!buildPossible || jobExists);
    if (ImGui::Button("Rebuild with code mods"))
    {
        StoreScannedSettings();
        Config_Save();
        std::string startError;
        if (!currentGame)
        {
            ReplaceOutcomeMessage("The build could not start: no game is selected.", false);
        }
        else if (!GameBuild_Start(*currentGame, startError, onSet.folderPaths))
        {
            ReplaceOutcomeMessage("The build could not start: " + startError, false);
        }
    }
    ImGui::EndDisabled();
    OfferHelpForLastItem("Compiles a fresh copy of the game's code from every switched-on code mod, following "
                         "the list order. Expect several minutes; when finished, the launcher restarts on it.");
    if (!buildState.ok && !buildState.message.empty())
    {
        // Wrapped so a long compiler reason breaks onto further lines instead of running off the tab.
        ImGui::PushStyleColor(ImGuiCol_Text, kFailureColour);
        ImGui::TextWrapped("The last build failed: %s", buildState.message.c_str());
        ImGui::PopStyleColor();
    }
}

void DrawKeptBuilds()
{
    ModsTabState& tabState = TabState();
    const GameInfo* currentGame = Game_Current();
    if (!currentGame) return;
    KeptBuildsSummary& keptBuilds = tabState.keptBuilds;
    const uint64_t nowTick = Platform_TickMs();
    if (keptBuilds.refreshForced || nowTick - keptBuilds.lastRefreshTick >= kKeptBuildsRefreshMilliseconds)
    {
        uint64_t byteTotal = 0;
        keptBuilds.buildCount = GameDll_OtherBuilds(*currentGame, &byteTotal).size();
        keptBuilds.totalBytes = byteTotal;
        keptBuilds.lastRefreshTick = nowTick;
        keptBuilds.refreshForced = false;
    }
    if (keptBuilds.buildCount == 0 || GameBuild_Peek().running) return;

    ImGui::Spacing();
    const bool oneBuild = keptBuilds.buildCount == 1;
    ImGui::TextDisabled("%zu build%s for other code-mod choices take%s %s; they stay so going back needs no rebuild.",
                        keptBuilds.buildCount, oneBuild ? "" : "s", oneBuild ? "s" : "",
                        GigabyteText(keptBuilds.totalBytes).c_str());
    ImGui::SameLine();
    // Like the other buttons that start work, unavailable while a download or install runs.
    ImGui::BeginDisabled(tabState.runningJob != nullptr);
    if (ImGui::SmallButton("Delete them"))
    {
        keptBuilds.deleteError.clear();
        GameDll_RemoveOtherBuilds(*currentGame, keptBuilds.deleteError);
        keptBuilds.refreshForced = true;
    }
    ImGui::EndDisabled();
    OfferHelpForLastItem("Frees the disk space of those builds. Choosing their code mods again then needs a rebuild.");
    if (!keptBuilds.deleteError.empty())
    {
        // Same red as above, broken over lines so every path in the error stays readable.
        ImGui::PushStyleColor(ImGuiCol_Text, kFailureColour);
        ImGui::TextWrapped("Some builds stayed: %s", keptBuilds.deleteError.c_str());
        ImGui::PopStyleColor();
    }
}

void DrawInstalledView()
{
    ModsTabState& tabState = TabState();
    DrawFolderInformation();
    if (tabState.hostOfFrame == SettingsHost::InGame) DrawRestartNotice();
    ImGui::Separator();

    std::vector<ModInfo>& scannedMods = tabState.installedMods.scannedMods;
    if (scannedMods.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("No mods yet. Pick some in the GameBanana tab, or put mod folders into the mods folder "
                           "and press Rescan.");
        ImGui::PopStyleColor();
    }
    else
    {
        ImGui::TextUnformatted("Load order: a mod higher up wins when two mods change the same file.");
        PendingMove pendingMove;
        {
            std::shared_ptr<GameBananaCatalog> catalog = tabState.catalog;
            std::lock_guard<std::mutex> catalogLock(catalog->catalogMutex);
            const int entryCount = static_cast<int>(scannedMods.size());
            for (int entryIndex = 0; entryIndex < entryCount; ++entryIndex)
                DrawModEntry(scannedMods[entryIndex], entryIndex, entryCount, pendingMove, *catalog);
        }
        if (pendingMove.fromIndex >= 0)
        {
            std::swap(scannedMods[pendingMove.fromIndex], scannedMods[pendingMove.toIndex]);
            tabState.setupChangedThisFrame = true;
        }
    }

    DrawTexturePackGroup();
    if (tabState.hostOfFrame == SettingsHost::Launcher)
    {
        DrawCodeBuildGroup();
        DrawKeptBuilds();
    }
}

// ---------------------------------------------------------------------------------------------
// Drawing: GameBanana browser (every function here runs with the catalog lock held)

std::vector<std::string> CategoriesOfCatalog(const GameBananaCatalog& catalog)
{
    std::vector<std::string> categories;
    for (const GbMod& modEntry : catalog.catalogMods)
        if (!modEntry.category.empty() &&
            std::find(categories.begin(), categories.end(), modEntry.category) == categories.end())
            categories.push_back(modEntry.category);
    return categories;
}

std::vector<size_t> FilteredAndSortedIndices(const GameBananaCatalog& catalog, const std::string& chosenCategory)
{
    const BrowserView& browser = TabState().browser;
    const std::string lowerSearch = LowerCaseText(browser.searchText);
    std::vector<size_t> matchingIndices;
    for (size_t modIndex = 0; modIndex < catalog.catalogMods.size(); ++modIndex)
    {
        const GbMod& modEntry = catalog.catalogMods[modIndex];
        if (!chosenCategory.empty() && modEntry.category != chosenCategory) continue;
        if (!lowerSearch.empty() && !TextContainsIgnoringCase(modEntry.name, lowerSearch) &&
            !TextContainsIgnoringCase(modEntry.author, lowerSearch))
            continue;
        matchingIndices.push_back(modIndex);
    }
    const auto& mods = catalog.catalogMods;
    std::function<bool(size_t, size_t)> comesFirst;
    switch (static_cast<SortChoice>(browser.sortChoice))
    {
    case SortChoice::NewestAdded:
        comesFirst = [&mods](size_t left, size_t right) { return mods[left].added > mods[right].added; };
        break;
    case SortChoice::MostViewed:
        comesFirst = [&mods](size_t left, size_t right) { return mods[left].views > mods[right].views; };
        break;
    case SortChoice::NameAlphabetical:
        comesFirst = [&mods](size_t left, size_t right) {
            return LowerCaseText(mods[left].name) < LowerCaseText(mods[right].name);
        };
        break;
    case SortChoice::RecentlyModified:
    default:
        comesFirst = [&mods](size_t left, size_t right) { return mods[left].modified > mods[right].modified; };
        break;
    }
    std::stable_sort(matchingIndices.begin(), matchingIndices.end(), comesFirst);
    return matchingIndices;
}

// Draws the search, category and sort controls; returns the chosen category ("" for all).
std::string DrawBrowserFilters(const GameBananaCatalog& catalog, bool& reloadWanted)
{
    BrowserView& browser = TabState().browser;
    const float fieldWidth = std::max(120.0f, ImGui::GetContentRegionAvail().x * 0.28f);
    ImGui::SetNextItemWidth(fieldWidth);
    ImGui::InputTextWithHint("##search", "Search", browser.searchText, kSearchTextCapacity);
    OfferHelpForLastItem("Keeps the mods whose name or author contains this text, upper or lower case alike.");

    const std::vector<std::string> categories = CategoriesOfCatalog(catalog);
    browser.categoryChoice = std::clamp(browser.categoryChoice, 0, static_cast<int>(categories.size()));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(fieldWidth * 0.8f);
    const char* categoryPreview =
        browser.categoryChoice == 0 ? "Any category" : categories[browser.categoryChoice - 1].c_str();
    if (ImGui::BeginCombo("##category", categoryPreview))
    {
        if (ImGui::Selectable("Any category", browser.categoryChoice == 0)) browser.categoryChoice = 0;
        for (size_t categoryIndex = 0; categoryIndex < categories.size(); ++categoryIndex)
        {
            const bool chosen = browser.categoryChoice == static_cast<int>(categoryIndex) + 1;
            if (ImGui::Selectable(categories[categoryIndex].c_str(), chosen))
                browser.categoryChoice = static_cast<int>(categoryIndex) + 1;
        }
        ImGui::EndCombo();
    }
    OfferHelpForLastItem("Shows only one kind of mod.");

    ImGui::SameLine();
    ImGui::SetNextItemWidth(fieldWidth * 0.8f);
    ImGui::Combo("##sort", &browser.sortChoice, kSortChoiceNames, IM_ARRAYSIZE(kSortChoiceNames));
    OfferHelpForLastItem("Sets the order of the list.");

    ImGui::SameLine();
    // Starts the same catalog load as "Look for updates", so it waits for a running job the same way.
    ImGui::BeginDisabled(TabState().runningJob != nullptr);
    if (ImGui::Button("Reload")) reloadWanted = true;
    ImGui::EndDisabled();
    OfferHelpForLastItem("Fetches the mod list from GameBanana again.");
    return browser.categoryChoice == 0 ? std::string() : categories[browser.categoryChoice - 1];
}

// Every change of selection drops a pending main-action focus request, so a request made for one
// entry never moves focus into another entry's details. A keyboard/controller activation sets its
// request after calling this, so it keeps its own.
void SelectBrowserMod(uint64_t modId)
{
    BrowserView& browser = TabState().browser;
    if (browser.selectedModId != modId) browser.mainActionFocusFrame = -1;
    browser.selectedModId = modId;
    browser.screenshotIndex = 0;
    browser.downloadFileIndex = 0;
}

void DrawBrowserList(const GameBananaCatalog& catalog, const std::vector<size_t>& matchingIndices)
{
    ModsTabState& tabState = TabState();
    BrowserView& browser = tabState.browser;
    if (matchingIndices.empty())
    {
        ImGui::TextDisabled("Nothing matches.");
        return;
    }
    const ImGuiStyle& style = ImGui::GetStyle();
    const float rowHeight = std::max(kThumbnailEdge, ImGui::GetTextLineHeight() * 2.0f + style.ItemSpacing.y);
    for (size_t modIndex : matchingIndices)
    {
        const GbMod& modEntry = catalog.catalogMods[modIndex];
        const bool selected = modEntry.id == browser.selectedModId;
        ImGui::PushID(std::to_string(modEntry.id).c_str());
        const ImVec2 rowStart = ImGui::GetCursorScreenPos();
        const bool clicked = ImGui::Selectable("##entry", selected, 0, ImVec2(0.0f, rowHeight));
        const bool focusedByNavigation = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
        if (clicked || (focusedByNavigation && !selected)) SelectBrowserMod(modEntry.id);
        if (clicked && ImGui::GetIO().NavVisible)
            browser.mainActionFocusFrame = ImGui::GetFrameCount();
        const ImVec2 rowEnd(ImGui::GetItemRectMax().x, rowStart.y + rowHeight);

        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->PushClipRect(rowStart, rowEnd, true);
        const ImVec2 pictureEnd(rowStart.x + kThumbnailEdge, rowStart.y + kThumbnailEdge);
        const ImTextureID thumbnail = modEntry.thumb.empty() ? ImTextureID_Invalid : UiImage_Get(modEntry.thumb);
        if (thumbnail != ImTextureID_Invalid)
            drawList->AddImage(thumbnail, rowStart, pictureEnd);
        else
            drawList->AddRectFilled(rowStart, pictureEnd, ImGui::GetColorU32(ImGuiCol_FrameBg));

        const float textLeft = pictureEnd.x + style.ItemSpacing.x;
        std::string firstLine = modEntry.name;
        if (const InstalledMod* record = RecordByModId(modEntry.id))
            firstLine += UpdateIsAvailable(*record, modEntry) ? "   [update]" : "   [installed]";
        drawList->AddText(ImVec2(textLeft, rowStart.y), ImGui::GetColorU32(ImGuiCol_Text), firstLine.c_str());
        std::string secondLine = modEntry.author;
        if (!modEntry.category.empty()) secondLine += (secondLine.empty() ? "" : " - ") + modEntry.category;
        drawList->AddText(ImVec2(textLeft, rowStart.y + ImGui::GetTextLineHeight() + style.ItemSpacing.y),
                          ImGui::GetColorU32(ImGuiCol_TextDisabled), secondLine.c_str());
        drawList->PopClipRect();
        ImGui::PopID();
    }
}

void DrawScreenshots(const GbMod& modEntry)
{
    BrowserView& browser = TabState().browser;
    if (modEntry.images.empty()) return;
    const int imageCount = static_cast<int>(modEntry.images.size());
    browser.screenshotIndex = std::clamp(browser.screenshotIndex, 0, imageCount - 1);

    const float availableWidth = ImGui::GetContentRegionAvail().x;
    const float heightLimit = std::min(kScreenshotHeightLimit, availableWidth * 0.75f);
    ImVec2 pictureSize(0.0f, 0.0f);
    const ImTextureID picture = UiImage_Get(modEntry.images[browser.screenshotIndex], &pictureSize);
    if (picture != ImTextureID_Invalid && pictureSize.x > 0.0f && pictureSize.y > 0.0f)
    {
        const float scale = std::min(availableWidth / pictureSize.x, heightLimit / pictureSize.y);
        ImGui::Image(picture, ImVec2(pictureSize.x * scale, pictureSize.y * scale));
    }
    else
    {
        const ImVec2 placeholderStart = ImGui::GetCursorScreenPos();
        const ImVec2 placeholderSize(std::min(availableWidth, heightLimit * 16.0f / 9.0f), heightLimit);
        ImGui::GetWindowDrawList()->AddRectFilled(
            placeholderStart, ImVec2(placeholderStart.x + placeholderSize.x, placeholderStart.y + placeholderSize.y),
            ImGui::GetColorU32(ImGuiCol_FrameBg));
        ImGui::Dummy(placeholderSize);
    }
    if (imageCount > 1)
    {
        if (ImGui::ArrowButton("previous_picture", ImGuiDir_Left))
            browser.screenshotIndex = (browser.screenshotIndex + imageCount - 1) % imageCount;
        OfferHelpForLastItem("Shows the previous picture.");
        ImGui::SameLine();
        ImGui::Text("%d / %d", browser.screenshotIndex + 1, imageCount);
        ImGui::SameLine();
        if (ImGui::ArrowButton("next_picture", ImGuiDir_Right))
            browser.screenshotIndex = (browser.screenshotIndex + 1) % imageCount;
        OfferHelpForLastItem("Shows the next picture.");
    }
}

// Called at the spot where the main action button is about to be drawn. A request stored on an
// earlier frame is spent here and reports true; a request from this very frame, or none at all,
// reports false and leaves the stored value as it was. Frames that never reach the button (details
// still loading, nothing to download) never call this, so the request carries over to them.
bool ClaimMainActionFocus(int& requestFrame, int frameNow)
{
    if (requestFrame < 0 || frameNow <= requestFrame) return false;
    requestFrame = -1;
    return true;
}

void DrawBrowserDetails(const std::shared_ptr<GameBananaCatalog>& catalog)
{
    ModsTabState& tabState = TabState();
    BrowserView& browser = tabState.browser;
    const GbMod* modEntry = browser.selectedModId ? CatalogModById(*catalog, browser.selectedModId) : nullptr;
    if (!modEntry)
    {
        ImGui::TextDisabled("No mod selected. Click a list entry for its details.");
        return;
    }

    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.35f);
    ImGui::TextWrapped("%s", modEntry->name.c_str());
    ImGui::PopFont();
    std::string factsLine = "by " + (modEntry->author.empty() ? std::string("unknown") : modEntry->author);
    if (!modEntry->category.empty()) factsLine += " | " + modEntry->category;
    if (!modEntry->version.empty()) factsLine += " | v" + modEntry->version;
    ImGui::TextDisabled("%s", factsLine.c_str());
    std::string countsLine = std::format("Changed {} | {} views", UtcDateText(modEntry->modified), modEntry->views);
    if (modEntry->details) countsLine += std::format(" | {} likes | {} downloads", modEntry->likes, modEntry->downloads);
    ImGui::TextDisabled("%s", countsLine.c_str());

    if (ImGui::Button("Open on GameBanana"))
        if (modEntry->url.rfind("https://", 0) == 0) Shell_OpenUrl(modEntry->url);
    OfferHelpForLastItem("Opens the mod's GameBanana page in the web browser.");

    const InstalledMod* record = RecordByModId(modEntry->id);
    const bool jobExists = tabState.runningJob != nullptr;
    if (record)
    {
        ImGui::SameLine();
        ImGui::BeginDisabled(jobExists);
        if (ImGui::Button("Remove")) RequestRemovalOfRecord(modEntry->id, modEntry->name);
        ImGui::EndDisabled();
        OfferHelpForLastItem(std::string("Takes away everything this mod installed, after you confirm. ") +
                             kRemovedFilesDestination);
    }

    const bool entryAwaitingDetails = catalog->pendingDetailIds.count(modEntry->id) != 0;
    if (!modEntry->details && !entryAwaitingDetails)
        RequestDetailsWhileLocked(catalog, { modEntry->id });
    // Checked again after the request: a fetch started this frame counts as loading, and so does the
    // wait before a failed fetch is tried again (the loading line stays until the next attempt).
    const bool detailsFetchUnderway = catalog->pendingDetailIds.count(modEntry->id) != 0 ||
                                      DetailsRetryWaitingWhileLocked(*catalog, modEntry->id);

    ImGui::Spacing();
    if (!modEntry->details)
    {
        if (detailsFetchUnderway)
            ImGui::TextDisabled("Fetching the details...");
        else
            ImGui::TextDisabled("The details could not be fetched.");
    }
    else
    {
        const std::vector<const GbFile*> offeredFiles = OfferedFilesOf(*modEntry);
        if (offeredFiles.empty())
        {
            ImGui::TextDisabled("This mod has no files to download.");
        }
        else
        {
            browser.downloadFileIndex =
                std::clamp(browser.downloadFileIndex, 0, static_cast<int>(offeredFiles.size()) - 1);
            const GbFile& chosenFile = *offeredFiles[browser.downloadFileIndex];
            if (offeredFiles.size() > 1)
            {
                const std::string chosenPreview = std::format("{} ({})", chosenFile.name, HumanSizeText(chosenFile.size));
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::BeginCombo("##file", chosenPreview.c_str()))
                {
                    for (size_t fileIndex = 0; fileIndex < offeredFiles.size(); ++fileIndex)
                    {
                        const std::string optionLabel =
                            std::format("{} ({})##{}", offeredFiles[fileIndex]->name,
                                        HumanSizeText(offeredFiles[fileIndex]->size), fileIndex);
                        if (ImGui::Selectable(optionLabel.c_str(), static_cast<int>(fileIndex) == browser.downloadFileIndex))
                            browser.downloadFileIndex = static_cast<int>(fileIndex);
                    }
                    ImGui::EndCombo();
                }
                OfferHelpForLastItem("Many mods come in a few variants; any of them usually works. The top one is the "
                                     "newest.");
            }
            if (!chosenFile.description.empty())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::TextWrapped("%s", chosenFile.description.c_str());
                ImGui::PopStyleColor();
            }
            if (!chosenFile.clean)
                ImGui::TextColored(kWarningColour, "GameBanana's automatic scan flagged this file.");

            const char* actionWord = !record ? "Install" : UpdateIsAvailable(*record, *modEntry) ? "Update" : "Reinstall";
            const std::string actionLabel = std::format("{} ({})", actionWord, HumanSizeText(chosenFile.size));
            const bool focusMainActionNow = ClaimMainActionFocus(browser.mainActionFocusFrame, ImGui::GetFrameCount());
            if (focusMainActionNow) ImGui::SetKeyboardFocusHere();
            ImGui::BeginDisabled(jobExists);
            if (ImGui::Button(actionLabel.c_str()))
            {
                if (!chosenFile.clean)
                {
                    FlaggedFileConfirmation& confirmation = tabState.flaggedConfirmation;
                    confirmation.isPending = true;
                    confirmation.flaggedModId = modEntry->id;
                    confirmation.flaggedFileId = chosenFile.id;
                    confirmation.flaggedFileName = chosenFile.name;
                    confirmation.popupNeedsOpening = true;
                }
                else
                {
                    StartInstallJob(*modEntry, chosenFile);
                }
            }
            ImGui::EndDisabled();
            OfferHelpForLastItem(tabState.hostOfFrame == SettingsHost::InGame
                                     ? "Downloads this file into the mods folder. Restart the game afterwards to use it."
                                     : "Downloads this file and sets it up in the mods folder.");
        }
    }

    ImGui::Spacing();
    DrawScreenshots(*modEntry);
    if (!modEntry->summary.empty())
    {
        ImGui::Spacing();
        ImGui::TextWrapped("%s", modEntry->summary.c_str());
    }
    if (!modEntry->text.empty())
    {
        ImGui::Separator();
        ImGui::TextWrapped("%s", modEntry->text.c_str());
    }
}

void DrawBrowserView()
{
    ModsTabState& tabState = TabState();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("These mods are shared by the gamebanana.com community; install only what you trust. Some "
                       "are made for Dolphin and have no effect here.");
    ImGui::PopStyleColor();

    std::shared_ptr<GameBananaCatalog> catalog = tabState.catalog;
    bool loadWanted = false;
    {
        std::lock_guard<std::mutex> catalogLock(catalog->catalogMutex);
        if (catalog->catalogState == CatalogState::NotLoaded) loadWanted = true;
    }
    if (loadWanted)
    {
        StartCatalogLoad();
        loadWanted = false;
    }
    {
        std::lock_guard<std::mutex> catalogLock(catalog->catalogMutex);
        if (catalog->catalogState == CatalogState::Failed)
        {
            ImGui::TextColored(kFailureColour, "The GameBanana list could not be loaded: %s", catalog->lastError.c_str());
            // Like "Reload" and "Look for updates": no new catalog load while a job runs.
            ImGui::BeginDisabled(tabState.runningJob != nullptr);
            if (ImGui::Button("Try again")) loadWanted = true;
            ImGui::EndDisabled();
            OfferHelpForLastItem("Asks GameBanana for the mod list once more.");
        }
        else if (catalog->catalogMods.empty() && catalog->catalogState == CatalogState::Loading)
        {
            ImGui::TextDisabled("Loading the mod list...");
        }
        else
        {
            if (tabState.testAids.preselectModId != 0 && tabState.browser.selectedModId == 0)
                SelectBrowserMod(tabState.testAids.preselectModId);
            const std::string chosenCategory = DrawBrowserFilters(*catalog, loadWanted);
            if (catalog->catalogState == CatalogState::Loading)
            {
                ImGui::SameLine();
                ImGui::TextDisabled("Loading...");
            }
            const std::vector<size_t> matchingIndices = FilteredAndSortedIndices(*catalog, chosenCategory);
            const ImVec2 paneArea = ImGui::GetContentRegionAvail();
            const float listWidth = std::max(200.0f, paneArea.x * 0.42f);
            if (ImGui::BeginChild("mod_list", ImVec2(listWidth, 0.0f), ImGuiChildFlags_NavFlattened))
                DrawBrowserList(*catalog, matchingIndices);
            ImGui::EndChild();
            ImGui::SameLine();
            if (ImGui::BeginChild("mod_details", ImVec2(0.0f, 0.0f), ImGuiChildFlags_NavFlattened))
                DrawBrowserDetails(catalog);
            ImGui::EndChild();
        }
    }
    if (loadWanted) StartCatalogLoad();
}

// ---------------------------------------------------------------------------------------------
// Test aids (environment variables, read once)

uint64_t DecimalNumberFromEnvironment(const char* variableName)
{
    const char* variableValue = std::getenv(variableName);
    if (!variableValue || !*variableValue) return 0;
    char* parseEnd = nullptr;
    const unsigned long long parsedNumber = std::strtoull(variableValue, &parseEnd, 10);
    return (parseEnd && *parseEnd == '\0') ? static_cast<uint64_t>(parsedNumber) : 0;
}

void ReadTestAidsOnce()
{
    TestAidSettings& testAids = TabState().testAids;
    if (testAids.environmentRead) return;
    testAids.environmentRead = true;
    if (const char* forcedView = std::getenv("RECOMP_UI_SHOT_MODS"))
    {
        const std::string lowerView = LowerCaseText(forcedView);
        if (lowerView == "browse") testAids.forcedSubView = kSubViewBrowser;
        if (lowerView == "gecko") testAids.forcedSubView = kSubViewGeckoCodes;
        if (testAids.forcedSubView >= 0) testAids.forcedDrawsRemaining = 2;
    }
    testAids.preselectModId = DecimalNumberFromEnvironment("RECOMP_UI_SHOT_MODS_SELECT");
    testAids.autoInstallModId = DecimalNumberFromEnvironment("RECOMP_MODS_AUTOINSTALL");
    testAids.autoInstallFinished = testAids.autoInstallModId == 0;
}

// One frame's step towards installing the requested mod's newest file.
void StepAutoInstall()
{
    ModsTabState& tabState = TabState();
    TestAidSettings& testAids = tabState.testAids;
    if (testAids.autoInstallFinished || tabState.runningJob) return;
    std::shared_ptr<GameBananaCatalog> catalog = tabState.catalog;
    bool loadWanted = false;
    {
        std::lock_guard<std::mutex> catalogLock(catalog->catalogMutex);
        if (catalog->catalogState == CatalogState::NotLoaded)
        {
            loadWanted = true;
        }
        else if (const GbMod* modEntry = CatalogModById(*catalog, testAids.autoInstallModId))
        {
            if (!modEntry->details)
            {
                RequestDetailsWhileLocked(catalog, { modEntry->id });
            }
            else if (const GbFile* newestFile = NewestFileOf(*modEntry))
            {
                StartInstallJob(*modEntry, *newestFile);
                testAids.autoInstallFinished = true;
            }
            // Details without any file: wait quietly and look again next frame.
        }
    }
    if (loadWanted) StartCatalogLoad();
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Public interface

std::vector<std::string> ModsUI_ActiveMods()
{
    EnsureScanned();
    std::vector<std::string> activeTitles;
    for (const ModInfo& modEntry : TabState().installedMods.scannedMods)
        if (ModIsOn(modEntry)) activeTitles.push_back(modEntry.title);
    return activeTitles;
}

std::vector<std::filesystem::path> ModsUI_CodeMods()
{
    EnsureScanned();
    return CollectCodeModOnSet().folderPaths;
}

bool ModsUI_Draw(SettingsHost host, const char*& help)
{
    ModsTabState& tabState = TabState();
    tabState.frameHelpText.clear();
    tabState.hostOfFrame = host;
    tabState.setupChangedThisFrame = false;
    EnsureScanned();
    if (CollectFinishedJob()) tabState.setupChangedThisFrame = true;
    ReadTestAidsOnce();
    StepAutoInstall();

    AchievementsUI_ModsNote();
    DrawStatusArea();

    int forcedSubView = -1;
    if (tabState.testAids.forcedDrawsRemaining > 0)
    {
        forcedSubView = tabState.testAids.forcedSubView;
        --tabState.testAids.forcedDrawsRemaining;
    }
    const int padChoice = SettingsUI_PadTab(tabState.subViewIndex, kSubViewCount, false);
    if (ImGui::BeginTabBar("mods_sub_views"))
    {
        const char* subViewNames[kSubViewCount] = { "My mods", "GameBanana", "Gecko codes" };
        for (int subViewIndex = 0; subViewIndex < kSubViewCount; ++subViewIndex)
        {
            if (!SettingsUI_TabItem(subViewNames[subViewIndex], subViewIndex, padChoice, forcedSubView == subViewIndex))
                continue;
            tabState.subViewIndex = subViewIndex;
            if (subViewIndex == kSubViewInstalled)
                DrawInstalledView();
            else if (subViewIndex == kSubViewBrowser)
                DrawBrowserView();
            else
                GeckoUI_Draw(host, tabState.release.gameIdentifier, tabState.frameHelpText);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    if (tabState.removal.isPending) DrawRemovalDialog();
    if (tabState.flaggedConfirmation.isPending) DrawFlaggedFileDialog();

    if (tabState.setupChangedThisFrame) StoreScannedSettings();
    help = tabState.frameHelpText.empty() ? nullptr : tabState.frameHelpText.c_str();
    return tabState.setupChangedThisFrame;
}

void ModsUI_SetRelease(const std::string& gameId, const std::string& dataDir)
{
    ModsTabState& tabState = TabState();
    tabState.release.gameIdentifier = gameId;
    tabState.release.dataFolder = dataDir;
    ScanModsFolder();
}
