// SPDX-License-Identifier: GPL-2.0-only
#include "achievements_ui.h"
#include "mods_ui.h"
#include "gecko_ui.h"
#include "../install/releases.h"
#include "ui_image.h"
#include "../config.h"
#include "../log.h"
#include "../mods/code_mods.h"
#include "../mods/gamebanana.h"
#include "../mods/image_patch.h"
#include "../mods/mod_install.h"
#include "../mods/mods.h"
#include "../cpu/game_build.h"
#include "../cpu/game_dll.h"
#include "../game.h"
#include "../net/http.h"
#include "../platform/md5.h"
#include "../platform/platform.h"
#include "../platform/ui.h"

#include <imgui.h>

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

namespace fs = std::filesystem;

namespace
{
// ---------------------------------------------------------------- installed mods
std::vector<ModInfo> s_mods;               // the mods folder as last scanned, in load order
std::vector<InstalledMod> s_records;       // mods/gamebanana.json
bool s_scanned = false;
std::string s_release;                     // game ID
fs::path s_dataDir;
std::string s_help;                        // hovered item's description

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
    return s;
}

std::string Utf8(const fs::path& p)
{
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

fs::path ModsDir() { return Mods_MainDir(g_config.modsDir); }

std::map<std::string, CodeModInfo> s_code;   // mod folder -> its code parts (code_mods.h)

void Scan()
{
    s_mods = Mods_Scan(Mods_Roots(g_config.modsDir), g_config.mods, s_release);
    s_records = ModInstall_Records(ModsDir());
    s_code.clear();
    for (auto& m : s_mods) s_code[m.folder] = CodeMods_Scan(m.dir);
    s_scanned = true;
}

InstallTargets Targets()
{
    InstallTargets t;
    t.modsDir = ModsDir();
    t.texturesDir = ModInstall_TexturesDir(g_config.texturePackDir);
    t.gameId = s_release;   // the installed release (set by the launcher; empty before an install)
    if (!s_dataDir.empty())
    {
        t.discFiles = ModInstall_DiscFiles(s_dataDir);
        // patches for the whole disc image: applied to the image the game came from
        t.discImage = ImagePatch_SourceImage(s_dataDir);
        fs::path data = s_dataDir, image = t.discImage, work = t.modsDir / ".image_patch";
        t.imagePatch = [data, image, work](const std::vector<ImagePatchJob>& jobs, std::atomic<bool>* cancel,
                                           const ImagePatchStatus& status) {
            return ImagePatch_Convert(image, data, work, jobs, cancel, status);
        };
    }
    return t;
}

const InstalledMod* RecordOfFolder(const std::string& folder)
{
    for (auto& r : s_records)
        for (auto& m : r.mods)
            if (Lower(m) == Lower(folder)) return &r;
    return nullptr;
}

const InstalledMod* RecordOf(uint64_t modId)
{
    for (auto& r : s_records)
        if (r.modId == modId) return &r;
    return nullptr;
}

// mods that load with the current settings differ from the ones the game started with
bool ChangedSinceStart()
{
    std::vector<std::string> now, loaded;
    for (auto& m : s_mods)
        if (m.enabled && m.forRelease) now.push_back(m.folder);
    for (auto& m : Mods_Loaded())
        if (m.enabled && m.forRelease) loaded.push_back(m.folder);
    return now != loaded;
}

void Hover(const std::string& text)
{
    if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) s_help = text;
}

std::string Date(int64_t t)
{
    if (!t) return "?";
    std::time_t tt = (std::time_t)t;
    std::tm tm{};
    gmtime_s(&tm, &tt);
    return std::format("{:04}-{:02}-{:02}", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

// removed files go to the Recycle Bin on Windows and are deleted on Linux (mod_install.cpp)
#ifdef _WIN32
#define RECOMP_TRASH(windows, other) windows
#else
#define RECOMP_TRASH(windows, other) other
#endif

std::string Size(uint64_t b)
{
    if (b >= 1000000) return std::format("{:.1f} MB", b / 1e6);
    return std::format("{} KB", (b + 999) / 1000);
}

void OpenUrl(const std::string& url)
{
    if (url.rfind("https://", 0) != 0) return;   // only web pages
    Shell_OpenUrl(url);
}

bool Md5Matches(const fs::path& file, const std::string& expected)
{
    if (expected.size() != 32) return true;   // GameBanana gave none
    uint8_t d[16];
    if (!Md5_File(file, d)) return false;
    std::string hex;
    for (uint8_t b : d) hex += std::format("{:02x}", b);
    return hex == Lower(expected);
}

// ---------------------------------------------------------------- GameBanana catalog
// Workers fetch outside the lock and publish under it; the UI draws under it.
struct Catalog
{
    std::mutex mutex;
    enum State { None, Loading, Ready, Failed } state = None;
    std::vector<GbMod> mods;
    std::string error;
    std::set<uint64_t> detailsPending;
};
std::shared_ptr<Catalog> s_cat = std::make_shared<Catalog>();

GbMod* FindMod(Catalog& c, uint64_t id)
{
    for (auto& m : c.mods)
        if (m.id == id) return &m;
    return nullptr;
}

// details of these mods (ids), one after the other; caller holds the lock
void FetchDetails(std::vector<uint64_t> ids)
{
    std::shared_ptr<Catalog> cat = s_cat;
    std::vector<GbMod> todo;
    for (uint64_t id : ids)
        if (GbMod* m = FindMod(*cat, id); m && !m->details && cat->detailsPending.insert(id).second) todo.push_back(*m);
    if (todo.empty()) return;
    std::thread([cat, todo]() mutable {
        for (auto& m : todo)
        {
            std::string error;
            bool ok = Gb_FetchDetails(m, error);
            if (!ok) LOG_WARN("mods: GameBanana details of {}: {}", m.id, error);
            std::lock_guard lk(cat->mutex);
            cat->detailsPending.erase(m.id);
            if (GbMod* dst = FindMod(*cat, m.id); dst && ok) *dst = m;
        }
    }).detach();
}

void LoadCatalog()
{
    std::shared_ptr<Catalog> cat = s_cat;
    {
        std::lock_guard lk(cat->mutex);
        if (cat->state == Catalog::Loading) return;
        cat->state = Catalog::Loading;
        cat->error.clear();
    }
    // installed mods: their details tell whether an update is out
    std::vector<uint64_t> installed;
    for (auto& r : s_records) installed.push_back(r.modId);
    std::thread([cat, installed] {
        std::vector<GbMod> mods;
        std::string error;
        bool ok = Gb_FetchList(mods, error);
        std::lock_guard lk(cat->mutex);
        if (!ok)
        {
            cat->state = Catalog::Failed;
            cat->error = error;
            LOG_WARN("mods: GameBanana: {}", error);
            return;
        }
        // keep details already loaded
        for (auto& m : mods)
            if (GbMod* old = FindMod(*cat, m.id); old && old->details) m = *old;
        cat->mods = std::move(mods);
        cat->state = Catalog::Ready;
        FetchDetails(installed);
    }).detach();
}

// the newest file of a mod (details loaded), or null
const GbFile* LatestFile(const GbMod& m)
{
    for (auto& f : m.files)
        if (!f.archived) return &f;
    return m.files.empty() ? nullptr : &m.files[0];
}

bool UpdateAvailable(const GbMod& m, const InstalledMod& r)
{
    const GbFile* f = LatestFile(m);
    return f && f->id != r.fileId && f->added > r.fileAdded;
}

// ---------------------------------------------------------------- install / remove jobs
struct Job
{
    std::mutex mutex;
    bool running = false, done = false;
    std::string what;            // "Downloading Silver..."
    HttpProgress progress;
    InstallResult result;
};
std::shared_ptr<Job> s_job;
std::string s_lastMessage;
bool s_lastOk = true;
// the last install was a patch for the whole disc image and the image is unknown: the user
// picks it and the same file is installed again
bool s_needsImage = false;
GbMod s_lastMod;
GbFile s_lastFile;

void StartInstall(const GbMod& m, const GbFile& f)
{
    if (s_job && s_job->running) return;
    s_lastMod = m;
    s_lastFile = f;
    s_needsImage = false;
    auto job = std::make_shared<Job>();
    job->running = true;
    job->what = std::format("Downloading {} ({})", m.name, f.name);
    s_job = job;
    InstallTargets t = Targets();
    // long steps (a patch for the whole disc image) say what they do on the progress line
    t.status = [job](const std::string& text) {
        std::lock_guard lk(job->mutex);
        job->what = text;
    };
    InstallSource src;
    src.modId = m.id;
    src.fileId = f.id;
    src.name = m.name;
    src.author = m.author;
    src.version = f.version.empty() ? m.version : f.version;
    src.fileName = f.name;
    src.fileAdded = f.added;
    std::string url = f.url, md5 = f.md5, fileName = f.name;
    // at most twice the size GameBanana lists (the checksum catches the rest)
    uint64_t maxBytes = f.size ? std::min(kHttpMaxDownload, f.size * 2 + (1 << 20)) : kHttpMaxDownload;
    LOG_INFO("mods: installing {} from GameBanana ({}, {} bytes)", m.name, f.name, f.size);
    std::thread([job, t, src, url, md5, fileName, maxBytes] {
        std::error_code ec;
        fs::path dir = t.modsDir / ".download";
        fs::create_directories(dir, ec);
        std::string safe;
        for (char c : fileName) safe += isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-' ? c : '_';
        fs::path file = dir / std::format("{}_{}", src.fileId, safe);
        InstallResult res;
        std::string error;
        if (!Http_Download(url, file, error, &job->progress, maxBytes))
            res.message = std::format("Download of {} failed: {}", src.name, error);
        else if (!Md5Matches(file, md5))
            res.message = std::format("The download of {} is damaged (checksum differs); try again.", src.name);
        else
        {
            {
                std::lock_guard lk(job->mutex);
                job->what = std::format("Installing {}", src.name);
            }
            // nothing an archive does may end the program (this is its own thread)
            try
            {
                res = ModInstall_Archive(file, src, t, &job->progress.cancel);
            }
            catch (const std::bad_alloc&)
            {
                res.message = std::format("Installing {} failed: not enough memory.", src.name);
            }
            catch (const std::exception& e)
            {
                res.message = std::format("Installing {} failed: {}", src.name, e.what());
            }
        }
        fs::remove(file, ec);
        fs::remove(dir, ec);   // when empty
        std::lock_guard lk(job->mutex);
        job->result = res;
        job->running = false;
        job->done = true;
    }).detach();
}

// a finished job: rescan; true when the mod setup changed
bool PollJob()
{
    std::shared_ptr<Job> job = s_job;
    if (!job) return false;
    InstallResult res;
    {
        std::lock_guard lk(job->mutex);
        if (!job->done) return false;
        res = job->result;
    }
    s_job.reset();
    s_lastOk = res.ok;
    s_needsImage = res.needsImage;
    s_lastMessage = res.message;
    for (auto& n : res.notes) s_lastMessage += "\n" + n;
    if (!res.ok) return false;
    // variants of one mod: only the first is on
    for (size_t i = 1; i < res.modFolders.size(); i++)
    {
        std::erase_if(g_config.mods, [&](const ModSetting& m) { return Lower(m.folder) == Lower(res.modFolders[i]); });
        g_config.mods.push_back({ res.modFolders[i], false });
    }
    Scan();
    g_config.mods = Mods_Settings(s_mods);
    return true;
}

// ---------------------------------------------------------------- popups
std::string s_removeFolder;     // asked: remove this mod folder ...
uint64_t s_removeModId = 0;     // ... or everything this GameBanana install added?
std::string s_removeName;
bool s_openRemove = false;

void AskRemove(const std::string& folder, uint64_t modId, const std::string& name)
{
    s_removeFolder = folder;
    s_removeModId = modId;
    s_removeName = name;
    s_openRemove = true;
}

// ---------------------------------------------------------------- installed tab
bool InstalledTab(SettingsHost host)
{
    bool changed = false;
    fs::path dir = ModsDir();
    ImGui::TextWrapped("File-replacement mods (skins, HUD changes, ...): one folder per mod in %s. "
                       "The installed game files are never changed.", Utf8(dir).c_str());
    if (ImGui::Button("Open mods folder"))
    {
        std::error_code ec;
        fs::create_directories(dir, ec);
        Shell_OpenFolder(dir);
    }
#ifdef _WIN32
    Hover("Open the mods folder in Explorer (created if it does not exist).");
#else
    Hover("Open the mods folder in the file manager (created if it does not exist).");
#endif
    ImGui::SameLine();
    if (ImGui::Button("Refresh")) Scan();
    Hover("Look for new or removed mods.");
    if (!s_records.empty())
    {
        ImGui::SameLine();
        if (ImGui::Button("Check for updates")) LoadCatalog();
        Hover("Ask GameBanana whether the mods installed from there have new versions.");
    }
    if (host == SettingsHost::InGame && ChangedSinceStart())
        ImGui::TextColored(ImGui::GetStyle().Colors[ImGuiCol_CheckMark], "Restart the game to load the changed mods.");

    ImGui::SeparatorText("Load order (a mod higher in the list wins when two replace the same file)");
    if (s_mods.empty())
        ImGui::TextDisabled("No mods yet. Get some from GameBanana in the next tab, or put mod folders in the mods folder.");
    int move = -1, moveBy = 0;
    std::lock_guard lk(s_cat->mutex);
    if (!s_mods.empty() && ImGui::BeginTable("mods", 4, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
    {
        ImGui::TableSetupColumn("Mod", ImGuiTableColumnFlags_WidthStretch, 3);
        ImGui::TableSetupColumn("Author", ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn("Version", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableHeadersRow();
        for (int i = 0; i < (int)s_mods.size(); i++)
        {
            ModInfo& m = s_mods[i];
            const InstalledMod* rec = RecordOfFolder(m.folder);
            const GbMod* gb = rec ? FindMod(*s_cat, rec->modId) : nullptr;
            ImGui::PushID(m.folder.c_str());   // focus follows a mod when it moves
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            std::string label = m.title + (host == SettingsHost::InGame ? " (restart)" : "");
            if (ImGui::Checkbox(label.c_str(), &m.enabled)) changed = true;
            std::string help = m.description.empty() ? m.title : m.title + ": " + m.description;
            help += " (folder " + m.folder + ", " + std::to_string(m.fileCount) + " files";
            if (rec) help += ", from GameBanana";
            help += ")";
            if (!m.forRelease) help += " Not for this release of the game (mod.ini releases), so it is not loaded.";
            Hover(help);
            if (!m.forRelease)
            {
                ImGui::SameLine();
                ImGui::TextDisabled("(not for this release)");
            }
            // a mod that changes the game's code only works in a program built with it
            auto code = s_code.find(m.folder);
            if (code != s_code.end() && code->second.HasCode())
            {
                const CodeModInfo& ci = code->second;
                CodeModBuild state = CodeMods_BuildState(m.folder, ci);
                const ImVec4 green(0.45f, 0.80f, 0.40f, 1), amber(0.95f, 0.75f, 0.30f, 1);
                ImGui::SameLine();
                if (state == CodeModBuild::BuiltIn) ImGui::TextColored(green, "[%s mod: built in]", ci.Kind());
                else if (state == CodeModBuild::Outdated) ImGui::TextColored(amber, "[%s mod: changed, rebuild]", ci.Kind());
                else ImGui::TextColored(amber, "[%s mod: needs a rebuild]", ci.Kind());
                std::string tip = "This mod changes the game's code";
                for (auto& part : ci.parts) tip += "\n  " + part;
                for (auto& u : ci.unsupported) tip += "\n  " + u + " (patch format not supported yet)";
                tip += state == CodeModBuild::BuiltIn
                           ? "\nThis program was built with it, as it is now."
                           : state == CodeModBuild::Outdated
                                 ? "\nThis program was built with an older version of its code: build the game again "
                                   "with it (Rebuild with code mods, below the list)."
                                 : "\nIts code is not in this program: build the game with it (Rebuild with code "
                                   "mods, below the list). Its replacement files and Gecko codes still load.";
                if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) s_help = tip;
            }
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(m.author.c_str());
            ImGui::TableNextColumn();
            if (gb && gb->details && UpdateAvailable(*gb, *rec))
            {
                const GbFile* f = LatestFile(*gb);
                std::string up = "Update" + (f->version.empty() ? std::string() : " to " + f->version);
                ImGui::BeginDisabled(s_job != nullptr);
                if (ImGui::Button(up.c_str())) StartInstall(*gb, *f);
                ImGui::EndDisabled();
                Hover(std::format("{} has a new file on GameBanana ({}, {}). " RECOMP_TRASH("The old files go to the Recycle Bin.", "The old files are deleted."),
                                  gb->name, f->name, Date(f->added)));
            }
            else
            {
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(m.version.c_str());
            }
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(i == 0);
            if (ImGui::ArrowButton("up", ImGuiDir_Up)) { move = i; moveBy = -1; }
            ImGui::EndDisabled();
            Hover("Move up: load earlier (wins over the mods below).");
            ImGui::SameLine();
            ImGui::BeginDisabled(i + 1 == (int)s_mods.size());
            if (ImGui::ArrowButton("down", ImGuiDir_Down)) { move = i; moveBy = 1; }
            ImGui::EndDisabled();
            Hover("Move down: load later.");
            ImGui::SameLine();
            ImGui::BeginDisabled(s_job != nullptr);
            if (ImGui::Button("Remove")) AskRemove(m.folder, 0, m.title);
            ImGui::EndDisabled();
            Hover(RECOMP_TRASH("Remove this mod (its folder goes to the Recycle Bin).", "Remove this mod (deletes its folder)."));
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (move >= 0)
    {
        std::swap(s_mods[move], s_mods[move + moveBy]);
        changed = true;
    }
    // code mods: a program built with the ones that are on (an off one that is built in is
    // left out by building again)
    bool needsBuild = false;
    std::vector<fs::path> codeMods;   // on, in load order
    std::vector<std::pair<std::string, std::string>> codeSet;   // their folders and fingerprints
    for (auto& m : s_mods)
    {
        auto c = s_code.find(m.folder);
        if (c == s_code.end() || !c->second.HasCode()) continue;
        bool on = m.enabled && m.forRelease;
        CodeModBuild state = CodeMods_BuildState(m.folder, c->second);
        if (on)
        {
            codeMods.push_back(m.dir);
            codeSet.push_back({ m.folder, c->second.fingerprint });
        }
        if (on ? state != CodeModBuild::BuiltIn : state != CodeModBuild::Missing) needsBuild = true;
    }
    if (needsBuild && host == SettingsHost::Launcher)
    {
        ImGui::SeparatorText("Code mods");
        GameBuildState b = GameBuild_Peek();   // the launcher polls it and restarts when it has worked
        if (b.running)
        {
            std::string label = std::format("Step {} of {}: {}", b.step, b.steps, b.text);
            if (b.total) label += std::format(" ({} / {})", b.done, b.total);
            ImGui::TextUnformatted(label.c_str());
            // no count while it reads the game: a moving bar shows it is working
            float frac = b.total ? (float)b.done / b.total : -1.0f * (float)ImGui::GetTime();
            ImGui::ProgressBar(frac, ImVec2(ImGui::GetFontSize() * 24, 0), b.total ? nullptr : "");
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) GameBuild_Cancel();
        }
        // this set of code mods was built before (game_dll.h keeps one library per set): use it
        // (a restart loads it) instead of building again
        else if (const GameInfo* g = Game_Current();
                 g && fs::exists(GameDll_PathFor(*g, CodeMods_ProfileIdOf(codeSet))) &&
                 GameDll_PathFor(*g, CodeMods_ProfileIdOf(codeSet)) != GameDll_LoadedPath())
        {
            ImGui::BeginDisabled(s_job != nullptr);
            if (ImGui::Button(codeMods.empty() ? "Use the game's own build" : "Use the build with these code mods"))
            {
                g_config.mods = Mods_Settings(s_mods);
                Config_Save();   // the mod order and switches the restarted launcher loads by
                LOG_INFO("mods: switching to {} (restarting)",
                         GameDll_PathFor(*g, CodeMods_ProfileIdOf(codeSet)).filename().string());
                Platform_Restart(false, false);
            }
            ImGui::EndDisabled();
            Hover("The game's code was built with exactly these code mods before; the launcher opens again with "
                  "that build (no rebuild).");
            ImGui::SameLine();
            ImGui::TextWrapped("A build with the code mods as they are set now (%zu on) is already there.",
                               codeMods.size());
        }
        else
        {
            std::string why;
            bool can = GameBuild_Available(why);
            ImGui::BeginDisabled(!can || s_job != nullptr);
            if (ImGui::Button("Rebuild with code mods"))
            {
                g_config.mods = Mods_Settings(s_mods);
                Config_Save();   // the mod order and switches the build follows
                const GameInfo* game = Game_Current();
                std::string error;
                if (!game || !GameBuild_Start(*game, error, codeMods))
                {
                    s_lastOk = false;
                    s_lastMessage = "The rebuild could not start: " + (game ? error : std::string("no game selected"));
                }
            }
            ImGui::EndDisabled();
            Hover("Build the game's code again with the code mods that are on, in this load order. It takes a few "
                  "minutes; the launcher opens again with the new code when it is done.");
            ImGui::SameLine();
            if (can)
                ImGui::TextWrapped("The game's code is not built with the code mods as they are set now (%zu on).",
                                   codeMods.size());
            else
                ImGui::TextWrapped("It can't be rebuilt here: %s.", why.c_str());
            if (!b.ok && !b.message.empty())   // (a build that worked restarts the launcher)
                ImGui::TextWrapped("The last build didn't work: %s", b.message.c_str());
        }
    }
    // builds of the game's code for other sets of code mods (game_dll.h): kept so switching
    // back needs no rebuild; about as big as the game's code each
    if (const GameInfo* g = Game_Current(); g && host == SettingsHost::Launcher)
    {
        static uint64_t nextLook = 0, bytes = 0;
        static size_t count = 0;
        static std::string removeError;
        if (Platform_TickMs() >= nextLook)   // (the folder, every 2 seconds)
        {
            nextLook = Platform_TickMs() + 2000;
            count = GameDll_OtherBuilds(*g, &bytes).size();
        }
        if (count && !GameBuild_Peek().running)
        {
            ImGui::TextDisabled("%zu build(s) of the game's code for other code mods kept (%.1f GB), so switching back "
                                "needs no rebuild.", count, bytes / 1073741824.0);
            ImGui::SameLine();
            if (ImGui::SmallButton("Remove them##otherbuilds"))
            {
                removeError.clear();
                GameDll_RemoveOtherBuilds(*g, removeError);
                nextLook = 0;
            }
            if (!removeError.empty()) ImGui::TextWrapped("They couldn't all be removed: %s", removeError.c_str());
        }
    }
    // texture packs installed from GameBanana
    bool header = false;
    for (auto& r : s_records)
    {
        if (r.textures.empty() || !r.mods.empty()) continue;
        if (!header) ImGui::SeparatorText("Texture packs from GameBanana");
        header = true;
        ImGui::PushID((int)r.modId);
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%s", r.name.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("(textures/%s)", r.textures[0].c_str());
        ImGui::SameLine();
        ImGui::BeginDisabled(s_job != nullptr);
        if (ImGui::Button("Remove")) AskRemove("", r.modId, r.name);
        ImGui::EndDisabled();
        Hover(RECOMP_TRASH("Remove this texture pack (to the Recycle Bin).", "Remove this texture pack (deletes it)."));
        ImGui::PopID();
    }
    if (changed) g_config.mods = Mods_Settings(s_mods);
    return changed;
}

// ---------------------------------------------------------------- browse tab
uint64_t s_selected = 0;
int s_image = 0;            // screenshot shown
int s_category = 0, s_sort = 0;
char s_search[128] = "";
size_t s_fileChoice = 0;
bool s_openFlagged = false;     // the file was flagged by GameBanana's check: confirm
bool s_focusActions = false;    // move keyboard/controller focus to the selected mod's buttons

bool Matches(const GbMod& m, const std::string& category)
{
    if (!category.empty() && m.category != category) return false;
    std::string q = Lower(s_search);
    if (q.empty()) return true;
    return Lower(m.name).find(q) != std::string::npos || Lower(m.author).find(q) != std::string::npos;
}

void DrawList(Catalog& c, const std::vector<std::string>& categories)
{
    std::string category = s_category > 0 && s_category < (int)categories.size() ? categories[s_category] : "";
    std::vector<const GbMod*> shown;
    for (auto& m : c.mods)
        if (Matches(m, category)) shown.push_back(&m);
    std::stable_sort(shown.begin(), shown.end(), [](const GbMod* a, const GbMod* b) {
        switch (s_sort)
        {
        case 1: return a->added > b->added;
        case 2: return a->views > b->views;
        case 3: return Lower(a->name) < Lower(b->name);
        default: return a->modified > b->modified;
        }
    });
    float rowH = ImGui::GetTextLineHeight() * 2.6f;
    float thumbW = rowH * 16 / 9;
    if (shown.empty()) ImGui::TextDisabled("No mods match.");
    for (const GbMod* m : shown)
    {
        ImGui::PushID((int)m->id);
        bool sel = m->id == s_selected;
        ImVec2 p = ImGui::GetCursorScreenPos();
        bool pressed = ImGui::Selectable("##mod", sel, 0, ImVec2(0, rowH));
        // keyboard/controller: moving onto an entry shows it, pressing it goes to its buttons
        if (pressed && ImGui::GetIO().NavVisible) s_focusActions = true;
        if (pressed || (ImGui::IsItemFocused() && !sel && ImGui::GetIO().NavVisible))
        {
            s_selected = m->id;
            s_image = 0;
            s_fileChoice = 0;
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImTextureID tex = UiImage_Get(m->thumb);
        if (tex) dl->AddImage(ImTextureRef(tex), p, ImVec2(p.x + thumbW, p.y + rowH));
        else dl->AddRectFilled(p, ImVec2(p.x + thumbW, p.y + rowH), ImGui::GetColorU32(ImGuiCol_FrameBg));
        float x = p.x + thumbW + ImGui::GetStyle().ItemSpacing.x;
        const InstalledMod* rec = RecordOf(m->id);
        std::string title = m->name;
        if (rec) title += m->details && UpdateAvailable(*m, *rec) ? "  [update]" : "  [installed]";
        dl->PushClipRect(ImVec2(x, p.y), ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowWidth(), p.y + rowH), true);
        dl->AddText(ImVec2(x, p.y + 2), ImGui::GetColorU32(ImGuiCol_Text), title.c_str());
        std::string sub = m->author + "  -  " + m->category;
        dl->AddText(ImVec2(x, p.y + ImGui::GetTextLineHeight() * 1.3f), ImGui::GetColorU32(ImGuiCol_TextDisabled), sub.c_str());
        dl->PopClipRect();
        ImGui::PopID();
    }
}

void DrawDetails(Catalog& c, SettingsHost host)
{
    GbMod* m = FindMod(c, s_selected);
    if (!m)
    {
        ImGui::TextDisabled("Pick a mod on the left.");
        return;
    }
    if (!m->details && !c.detailsPending.count(m->id)) FetchDetails({ m->id });
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.3f);
    ImGui::TextWrapped("%s", m->name.c_str());
    ImGui::PopFont();
    ImGui::TextDisabled("by %s  -  %s%s%s", m->author.c_str(), m->category.c_str(),
                        m->version.empty() ? "" : "  -  version ", m->version.c_str());
    ImGui::TextDisabled("updated %s  -  %u views%s", Date(m->modified).c_str(), m->views,
                        m->details ? std::format("  -  {} likes  -  {} downloads", m->likes, m->downloads).c_str() : "");

    // actions first (next to the list, for controller navigation), then the screenshots
    const InstalledMod* rec = RecordOf(m->id);
    if (!m->details)
        ImGui::TextDisabled(c.detailsPending.count(m->id) ? "Loading..." : "Cannot load the details.");
    else
    {
        std::vector<const GbFile*> files;
        for (auto& f : m->files)
            if (!f.archived) files.push_back(&f);
        if (files.empty())
            for (auto& f : m->files) files.push_back(&f);
        if (files.empty())
            ImGui::TextDisabled("No downloads.");
        else
        {
            s_fileChoice = std::min(s_fileChoice, files.size() - 1);
            if (files.size() > 1)
            {
                ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
                std::string cur = std::format("{} ({})", files[s_fileChoice]->name, Size(files[s_fileChoice]->size));
                if (ImGui::BeginCombo("##file", cur.c_str()))
                {
                    for (size_t i = 0; i < files.size(); i++)
                    {
                        std::string item = std::format("{} ({})", files[i]->name, Size(files[i]->size));
                        if (ImGui::Selectable(item.c_str(), i == s_fileChoice)) s_fileChoice = i;
                    }
                    ImGui::EndCombo();
                }
                Hover("This mod has several downloads (often a Storybook Mod Manager version and a manual one). "
                      "Either usually works; the first is the newest.");
            }
            const GbFile& f = *files[s_fileChoice];
            if (!f.description.empty()) ImGui::TextDisabled("%s", f.description.c_str());
            bool update = rec && UpdateAvailable(*m, *rec);
            const char* label = !rec ? "Install" : update ? "Update" : "Reinstall";
            if (s_focusActions)
            {
                ImGui::SetKeyboardFocusHere();
                s_focusActions = false;
            }
            ImGui::BeginDisabled(s_job != nullptr);
            if (ImGui::Button(std::format("{} ({})", label, Size(f.size)).c_str()))
            {
                if (!f.clean) s_openFlagged = true;
                else StartInstall(*m, f);
            }
            ImGui::EndDisabled();
            Hover(host == SettingsHost::InGame ? "Download and install it; the game then needs a restart."
                                               : "Download and install it into the mods folder.");
            if (rec)
            {
                ImGui::SameLine();
                ImGui::BeginDisabled(s_job != nullptr);
                if (ImGui::Button("Remove")) AskRemove("", rec->modId, m->name);
                Hover(RECOMP_TRASH("Remove everything this mod installed (to the Recycle Bin).", "Remove everything this mod installed (deletes it)."));
                ImGui::EndDisabled();
            }
            if (!f.clean) ImGui::TextColored(ImVec4(0.9f, 0.6f, 0.3f, 1), "GameBanana's file check flagged this file.");
            if (s_openFlagged)
            {
                ImGui::OpenPopup("Install a flagged file?");
                s_openFlagged = false;
            }
            if (ImGui::BeginPopupModal("Install a flagged file?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            {
                ImGui::Text("GameBanana's automatic check flagged %s.", f.name.c_str());
                ImGui::TextDisabled("Only install it if you trust the mod's author.");
                if (ImGui::Button("Install anyway")) { StartInstall(*m, f); ImGui::CloseCurrentPopup(); }
                ImGui::SameLine();
                if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Open page")) OpenUrl(m->url);
    Hover("Open the mod's GameBanana page in your web browser.");
    ImGui::Spacing();

    // screenshot
    if (!m->images.empty())
    {
        s_image = std::clamp(s_image, 0, (int)m->images.size() - 1);
        float w = ImGui::GetContentRegionAvail().x;
        ImVec2 size;
        ImTextureID tex = UiImage_Get(m->images[s_image], &size);
        float h = tex && size.x > 0 ? std::min(w * size.y / size.x, w * 0.6f) : w * 0.45f;
        float iw = tex && size.y > 0 ? h * size.x / size.y : w;
        if (tex) ImGui::Image(ImTextureRef(tex), ImVec2(iw, h));
        else ImGui::Dummy(ImVec2(w, h));
        if (m->images.size() > 1)
        {
            if (ImGui::ArrowButton("prev", ImGuiDir_Left)) s_image = (s_image + (int)m->images.size() - 1) % (int)m->images.size();
            ImGui::SameLine();
            ImGui::Text("%d / %d", s_image + 1, (int)m->images.size());
            ImGui::SameLine();
            if (ImGui::ArrowButton("next", ImGuiDir_Right)) s_image = (s_image + 1) % (int)m->images.size();
        }
    }

    if (!m->summary.empty()) ImGui::TextWrapped("%s", m->summary.c_str());
    ImGui::Separator();
    if (!m->text.empty()) ImGui::TextWrapped("%s", m->text.c_str());
}

void BrowseTab(SettingsHost host)
{
    std::shared_ptr<Catalog> cat = s_cat;
    bool load = false;
    {
        std::lock_guard lk(cat->mutex);
        load = cat->state == Catalog::None;
    }
    if (load) LoadCatalog();
    load = false;
    struct Reload { bool& load; ~Reload() { if (load) LoadCatalog(); } } reload{ load };   // after the lock below
    std::lock_guard lk(cat->mutex);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("Mods by the community from gamebanana.com. Only install what you trust; "
                       "code mods and Dolphin settings cannot work on the PC version.");
    ImGui::PopStyleColor();
    if (cat->state == Catalog::Loading && cat->mods.empty())
    {
        ImGui::Text("Loading the mod list from GameBanana...");
        return;
    }
    if (cat->state == Catalog::Failed)
    {
        ImGui::TextColored(ImVec4(0.9f, 0.4f, 0.3f, 1), "Cannot load the mod list: %s", cat->error.c_str());
        if (ImGui::Button("Try again")) load = true;
        return;
    }
    // filters
    std::vector<std::string> categories = { "All categories" };
    for (auto& m : cat->mods)
        if (std::find(categories.begin(), categories.end(), m.category) == categories.end() && !m.category.empty())
            categories.push_back(m.category);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11);
    ImGui::InputTextWithHint("##search", "Search", s_search, sizeof(s_search));
    Hover("Find mods by name or author.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
    s_category = std::clamp(s_category, 0, (int)categories.size() - 1);
    if (ImGui::BeginCombo("##category", categories[s_category].c_str()))
    {
        for (int i = 0; i < (int)categories.size(); i++)
            if (ImGui::Selectable(categories[i].c_str(), i == s_category)) s_category = i;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    static const char* sorts[] = { "Recently updated", "Newest", "Most viewed", "Name" };
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
    ImGui::Combo("##sort", &s_sort, sorts, 4);
    ImGui::SameLine();
    if (ImGui::Button("Reload")) load = true;

    if (ImGui::BeginTable("browse", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV,
                          ImVec2(0, ImGui::GetContentRegionAvail().y)))
    {
        ImGui::TableSetupColumn("list", ImGuiTableColumnFlags_WidthStretch, 0.42f);
        ImGui::TableSetupColumn("details", ImGuiTableColumnFlags_WidthStretch, 0.58f);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::BeginChild("list", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
        DrawList(*cat, categories);
        ImGui::EndChild();
        ImGui::TableNextColumn();
        ImGui::BeginChild("details", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
        DrawDetails(*cat, host);
        ImGui::EndChild();
        ImGui::EndTable();
    }
}

// test aids (UI screenshots, scripted install checks): RECOMP_UI_SHOT_MODS=browse opens the
// GameBanana tab (=gecko the Gecko codes tab), RECOMP_UI_SHOT_MODS_SELECT=<id> selects that mod,
// RECOMP_MODS_AUTOINSTALL=<id> installs its newest file once its details are loaded
void TestAids(bool& openBrowse, bool& openGecko)
{
    static const char* view = getenv("RECOMP_UI_SHOT_MODS");
    static const char* select = getenv("RECOMP_UI_SHOT_MODS_SELECT");
    static const char* install = getenv("RECOMP_MODS_AUTOINSTALL");
    static int frames = 0;
    bool early = frames++ < 2;
    openBrowse = view && !_stricmp(view, "browse") && early;
    openGecko = view && !_stricmp(view, "gecko") && early;
    if (select && !s_selected) s_selected = strtoull(select, nullptr, 10);
    static bool installed = false;
    if (install && !installed)
    {
        uint64_t id = strtoull(install, nullptr, 10);
        std::shared_ptr<Catalog> cat = s_cat;
        std::unique_lock lk(cat->mutex);
        if (cat->state == Catalog::None) { lk.unlock(); LoadCatalog(); return; }
        GbMod* m = FindMod(*cat, id);
        if (!m) return;
        if (!m->details) { if (!cat->detailsPending.count(id)) FetchDetails({ id }); return; }
        if (const GbFile* f = LatestFile(*m)) { StartInstall(*m, *f); installed = true; }
    }
}
}   // namespace

bool ModsUI_Draw(SettingsHost host, const char*& help)
{
    s_help.clear();
    if (!s_scanned) Scan();
    bool changed = PollJob();
    bool openBrowse = false, openGecko = false;
    TestAids(openBrowse, openGecko);
    // job status / last result
    if (s_job)
    {
        std::lock_guard lk(s_job->mutex);
        uint64_t total = s_job->progress.total, done = s_job->progress.done;
        float frac = total ? (float)((double)done / total) : 0.0f;
        std::string text = total ? std::format("{} / {}", Size(done), Size(total)) : Size(done);
        ImGui::ProgressBar(frac, ImVec2(ImGui::GetFontSize() * 12, 0), text.c_str());
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) s_job->progress.cancel = true;
        ImGui::TextWrapped("%s", s_job->what.c_str());   // long: a slower way's notice
    }
    else if (!s_lastMessage.empty())
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(s_lastOk ? ImVec4(0.45f, 0.80f, 0.40f, 1) : ImVec4(0.90f, 0.55f, 0.30f, 1), "%s",
                           s_lastMessage.c_str());
        ImGui::PopTextWrapPos();
        // a whole-image patch: pick the disc image (checked to be this game), then install again
        if (s_needsImage && ImGui::Button("Choose disc image..."))
        {
            fs::path image;
            if (Dialog_PickDiscImage(image))
            {
                std::string why = ImagePatch_SetSourceImage(s_dataDir, image, s_release);
                if (why.empty()) StartInstall(s_lastMod, s_lastFile);
                else s_lastMessage = why;
            }
        }
    }

    AchievementsUI_ModsNote();
    if (ImGui::BeginTabBar("modsView"))
    {
        static int selected = 0;
        int pick = SettingsUI_PadTab(selected, 3, false);
        if (SettingsUI_TabItem("Installed", 0, pick))
        {
            selected = 0;
            changed |= InstalledTab(host);
            ImGui::EndTabItem();
        }
        if (SettingsUI_TabItem("Get mods (GameBanana)", 1, pick, openBrowse))
        {
            selected = 1;
            BrowseTab(host);
            ImGui::EndTabItem();
        }
        if (SettingsUI_TabItem("Gecko codes", 2, pick, openGecko))
        {
            selected = 2;
            GeckoUI_Draw(host, s_release, s_help);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    // remove confirmation
    if (s_openRemove)
    {
        ImGui::OpenPopup("Remove mod?");
        s_openRemove = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Remove mod?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::Text("Remove %s?", s_removeName.c_str());
        ImGui::TextDisabled(RECOMP_TRASH("Its files go to the Recycle Bin.", "Its files are deleted."));
        if (ImGui::Button("Remove"))
        {
            std::string msg;
            s_lastOk = s_removeModId ? ModInstall_Remove(Targets(), s_removeModId, msg)
                                     : ModInstall_RemoveFolder(Targets(), s_removeFolder, msg);
            s_lastMessage = msg;
            Scan();
            g_config.mods = Mods_Settings(s_mods);
            changed = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    help = s_help.empty() ? nullptr : s_help.c_str();
    return changed;
}

void ModsUI_SetRelease(const std::string& gameId, const std::string& dataDir)
{
    s_release = gameId;
    s_dataDir = dataDir;
    Scan();
}

std::vector<fs::path> ModsUI_CodeMods()
{
    if (!s_scanned) Scan();
    std::vector<fs::path> dirs;
    for (auto& m : s_mods)
    {
        auto c = s_code.find(m.folder);
        if (c != s_code.end() && c->second.HasCode() && m.enabled && m.forRelease) dirs.push_back(m.dir);
    }
    return dirs;
}

std::vector<std::string> ModsUI_ActiveMods()
{
    if (!s_scanned) Scan();
    std::vector<std::string> titles;
    for (auto& m : s_mods)
        if (m.enabled && m.forRelease) titles.push_back(m.title);
    return titles;
}
