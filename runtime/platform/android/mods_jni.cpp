// SPDX-License-Identifier: GPL-3.0-or-later
// The app's Mods screen (ModsActivity, the app's main process): a game's mods and Gecko codes,
// as the desktop hub's Mods tab (ui/mods_ui.cpp) and its Gecko codes tab (ui/gecko_ui.cpp):
// the installed mods with their switches, load order and removal; installing a mod archive the
// player picks, or one from the game's page on GameBanana (mods/gamebanana.h); and the game's
// Gecko code list (gecko/gecko_list.h) with the code database's download. The same files as on
// the desktop, in the game's folder in the app (games/<game>/mods, gecko/, config.ini [Mods]).
// The blocking calls (lists, downloads, installs) run on the app's worker threads.
#include "android.h"
#include "../../config.h"
#include "../../cpu/game_dll.h"
#include "../../game.h"
#include "../../game_folder.h"
#include "../../gecko/gecko_list.h"
#include "../../install/releases.h"
#include "../../log.h"
#include "../../mods/code_mods.h"
#include "../../mods/gamebanana.h"
#include "../../mods/image_patch.h"
#include "../../mods/mod_install.h"
#include "../../mods/mods.h"
#include "../../net/http.h"
#include "../../platform/md5.h"
#include "../../platform/utf8_path.h"

#include <jni.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace fs = std::filesystem;

// install/install.h (not included: its InstallResult is the disc installer's, not mod_install.h's)
std::string Install_GameId(const std::filesystem::path& image);

namespace
{
std::string Str(JNIEnv* env, jstring s)
{
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out = c ? c : "";
    if (c) env->ReleaseStringUTFChars(s, c);
    return out;
}

jobjectArray Strings(JNIEnv* env, const std::vector<std::string>& rows)
{
    jobjectArray out = env->NewObjectArray((jsize)rows.size(), env->FindClass("java/lang/String"), nullptr);
    for (jsize i = 0; i < (jsize)rows.size(); i++)
    {
        jstring s = Android_NewString(env, rows[i].c_str());
        env->SetObjectArrayElement(out, i, s);
        env->DeleteLocalRef(s);
    }
    return out;
}

// paths to and from the UTF-8 text Java hands over
std::string U8(const fs::path& p) { return PathToUtf8(p); }
fs::path P(const std::string& s) { return PathFromUtf8(s); }

// (tabs and line breaks would split the rows)
std::string Clean(std::string s)
{
    for (char& c : s)
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return s;
}

// ASCII lower case (folder names are compared without case, as on the desktop)
std::string Lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

// The screen's state below is used from the app's UI thread and its worker threads: one lock
// for all of it (never held during a network call)
std::mutex s_mutex;
std::string s_release;                   // the release the screen is for
std::string s_dataDir;
std::vector<ModInfo> s_mods;             // as last scanned, in load order
std::map<uint64_t, GbMod> s_gb;          // GameBanana mods by id, as last fetched
HttpProgress s_progress;                 // a download under way

// Makes a release's game the current one, with its own settings (its code is not loaded)
bool Select(const std::string& releaseId)
{
    const GameRelease* r = Release_Find(releaseId);
    if (!r || !r->gameInfo) return false;
    Game_SetCurrent(r->gameInfo);
    GameFolder_UseSettings(*r->gameInfo);
    s_release = releaseId;
    return true;
}

fs::path ModsDir() { return Mods_MainDir(g_config.modsDir); }

// s_mods from the mod folders, in the saved order
void Scan() { s_mods = Mods_Scan(Mods_Roots(g_config.modsDir), g_config.mods, s_release); }

// a new download or install: nothing done yet, not canceled
void ResetProgress()
{
    s_progress.done = 0;
    s_progress.total = 0;
    s_progress.cancel = false;
}

void SaveOrder()
{
    g_config.mods = Mods_Settings(s_mods);
    Config_Save();
}

// image: the disc image of the game (a path the app can open, /proc/self/fd/<n>) for a mod made
// as a patch for the whole image; empty: such a mod asks for it (InstallResult::needsImage),
// since the app reads a disc only while installing and keeps no path to it
InstallTargets Targets(const std::string& image = "")
{
    InstallTargets t;
    t.modsDir = ModsDir();
    t.texturesDir = ModInstall_TexturesDir(g_config.texturePackDir);
    t.gameId = s_release;
    t.recycle = false;   // (no recycle bin on a phone)
    if (!s_dataDir.empty())
    {
        t.discFiles = ModInstall_DiscFiles(P(s_dataDir));
        t.discImage = P(image);
        fs::path data = P(s_dataDir), img = t.discImage, work = t.modsDir / ".image_patch";
        t.imagePatch = [data, img, work](const std::vector<ImagePatchJob>& jobs, std::atomic<bool>* cancel,
                                         const ImagePatchStatus& status) {
            return ImagePatch_Convert(img, data, work, jobs, cancel, status);
        };
    }
    return t;
}

// an install that needs the disc image (needsImage): the archive is kept until it is given
struct Retry
{
    fs::path archive;
    InstallSource src;
    bool deleteAfter = false;   // the archive is the app's own copy (a download, or a picked file)
} s_retry;

void Drop(const fs::path& archive, bool deleteAfter)
{
    std::error_code ec;
    if (deleteAfter) fs::remove(archive, ec);
    fs::remove(archive.parent_path(), ec);   // (when empty: .download/)
}

// An install's outcome for the app: ["1"/"0", message], or ["0", message, "image"] when the
// disc image is needed first
std::vector<std::string> Finish(const InstallResult& res)
{
    std::string message = res.message;
    for (const std::string& note : res.notes) message += "\n" + note;
    if (res.needsImage) return { "0", message, "image" };
    if (res.ok)
    {
        // a mod with variants: only the first one starts on, the others are added off
        for (size_t i = 1; i < res.modFolders.size(); i++)
        {
            const std::string folder = res.modFolders[i];
            std::erase_if(g_config.mods, [&](const ModSetting& s) { return Lower(s.folder) == Lower(folder); });
            g_config.mods.push_back({ folder, false });
        }
        Scan();
        SaveOrder();
    }
    return { res.ok ? "1" : "0", message };
}

InstallResult InstallArchive(const fs::path& file, const InstallSource& src, const std::string& image = "")
{
    InstallResult res;
    try
    {
        res = ModInstall_Archive(file, src, Targets(image), &s_progress.cancel);
    }
    catch (const std::bad_alloc&)
    {
        res.message = std::format("Installing {} failed: not enough memory.", src.name);
    }
    catch (const std::exception& e)
    {
        res.message = std::format("Installing {} failed: {}", src.name, e.what());
    }
    return res;
}

// ---- Gecko codes: gecko/<game ID>.ini in the game's folder (as gecko_ui.cpp)
fs::path GeckoFile() { return GameFolder_Current() / "gecko" / (s_release + ".ini"); }

std::string ReadFile(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return f ? std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()) : "";
}

// Saves the code list into the game's Gecko file (through a .tmp file and a rename, so a
// failed write never leaves half a file)
bool WriteGecko(const std::string& original, const std::vector<GeckoListCode>& codes, std::string& error)
{
    fs::path file = GeckoFile(), tmp = file;
    tmp += ".tmp";
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::string text = GeckoList_WriteIni(original, codes);
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(text.data(), (std::streamsize)text.size());
        f.close();
        if (!f)
        {
            error = std::format("Could not write {}.", U8(file));
            return false;
        }
    }
    fs::rename(tmp, file, ec);
    if (ec)
    {
        error = std::format("Could not save {}: {}", U8(file), ec.message());
        return false;
    }
    return true;
}
}   // namespace

#define NATIVE(ret, name) extern "C" JNIEXPORT ret JNICALL Java_io_github_flankrat_recomparch_NativeLibrary_##name

// The release's mods, one row each, then the "dir" and "code" rows (empty: unknown release)
NATIVE(jobjectArray, modsOpen)(JNIEnv* env, jclass, jstring releaseId, jstring dataDir)
{
    std::lock_guard lk(s_mutex);
    if (!Select(Str(env, releaseId))) return Strings(env, {});
    s_dataDir = Str(env, dataDir);
    Scan();
    std::vector<InstalledMod> records = ModInstall_Records(ModsDir());
    std::vector<std::string> rows;
    std::vector<std::pair<std::string, std::string>> codeMods;   // (folder, fingerprint) of the code mods in use
    for (const ModInfo& m : s_mods)
    {
        CodeModInfo code = CodeMods_Scan(m.dir);
        // the GameBanana mod it came from: the last install record that lists its folder
        uint64_t gbId = 0;
        std::string key = Lower(m.folder);
        for (const InstalledMod& r : records)
            for (const std::string& f : r.mods)
                if (Lower(f) == key) gbId = r.modId;
        if (code.HasCode() && m.enabled && m.forRelease) codeMods.push_back({ m.folder, code.fingerprint });
        rows.push_back(std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}", Clean(m.folder), Clean(m.title), Clean(m.author),
                                   Clean(m.version), Clean(m.description), m.enabled ? 1 : 0, m.forRelease ? 1 : 0,
                                   m.fileCount, code.Kind(), gbId));
    }
    rows.push_back("dir\t" + Clean(U8(ModsDir())));
    // whether the game's code is built with exactly these code mods
    bool built = false;
    if (const GameInfo* game = Game_Current())
    {
        std::error_code ec;
        built = fs::exists(GameDll_PathFor(*game, CodeMods_ProfileIdOf(codeMods)), ec);
    }
    rows.push_back(std::format("code\t{}\t{}", codeMods.size(), built ? 1 : 0));
    return Strings(env, rows);
}

NATIVE(void, modsSetEnabled)(JNIEnv* env, jclass, jstring folder, jboolean on)
{
    std::string name = Str(env, folder);
    std::lock_guard lk(s_mutex);
    for (ModInfo& m : s_mods)
        if (m.folder == name) m.enabled = on != JNI_FALSE;
    SaveOrder();
}

NATIVE(void, modsMove)(JNIEnv* env, jclass, jstring folder, jint by)
{
    std::string name = Str(env, folder);
    std::lock_guard lk(s_mutex);
    for (size_t i = 0; i < s_mods.size(); i++)
    {
        if (s_mods[i].folder != name) continue;
        long long to = (long long)i + by;
        if (to >= 0 && to < (long long)s_mods.size()) std::swap(s_mods[i], s_mods[(size_t)to]);
        break;
    }
    SaveOrder();
}

// "" when removed, else why not
NATIVE(jstring, modsRemove)(JNIEnv* env, jclass, jstring folder)
{
    std::string name = Str(env, folder);
    std::lock_guard lk(s_mutex);
    std::string message;
    bool ok = ModInstall_RemoveFolder(Targets(), name, message);
    Scan();
    SaveOrder();
    return Android_NewString(env, ok ? std::string() : message);
}

// A mod archive the player picked (the app's own copy: removed afterwards)
NATIVE(jobjectArray, modsInstallFile)(JNIEnv* env, jclass, jstring path, jstring name)
{
    std::string file = Str(env, path), fileName = Str(env, name);
    std::lock_guard lk(s_mutex);
    InstallSource src;
    src.name = fileName;
    src.fileName = fileName;
    ResetProgress();
    LOG_INFO("mods: installing {} from a file", fileName);
    fs::path archive = P(file);
    InstallResult res = InstallArchive(archive, src);
    if (res.needsImage)
        s_retry = { archive, src, true };
    else
        Drop(archive, true);
    return Strings(env, Finish(res));
}

// The waiting install again, now with the disc image the player picked
NATIVE(jobjectArray, modsRetry)(JNIEnv* env, jclass, jstring imagePath)
{
    std::string image = Str(env, imagePath);
    std::lock_guard lk(s_mutex);
    Retry retry = std::move(s_retry);
    s_retry = Retry{};
    if (retry.archive.empty()) return Strings(env, { "0", "There is no mod waiting to be installed." });
    std::string id = Install_GameId(P(image));
    if (id != s_release)
    {
        std::string message = id.empty() ? std::string("That file isn't a GameCube or Wii disc image.")
                                         : std::format("That disc image is {}; this mod needs {}.", id, s_release);
        s_retry = std::move(retry);
        return Strings(env, { "0", message, "image" });
    }
    ResetProgress();
    LOG_INFO("mods: installing {} again with the disc image", retry.src.name);
    InstallResult res = InstallArchive(retry.archive, retry.src, image);
    if (res.needsImage)
        s_retry = retry;
    else
        Drop(retry.archive, retry.deleteAfter);
    return Strings(env, Finish(res));
}

NATIVE(void, modsRetryCancel)(JNIEnv*, jclass)
{
    std::lock_guard lk(s_mutex);
    if (!s_retry.archive.empty()) Drop(s_retry.archive, s_retry.deleteAfter);
    s_retry = Retry{};
}

// ---- GameBanana

// The game's mods on GameBanana, one row each ("error\t..." when they can't be listed)
NATIVE(jobjectArray, gbList)(JNIEnv* env, jclass)
{
    if (GameBanana_GameId() == 0) return Strings(env, { "error\t" });   // (the game has no page there)
    std::vector<GbMod> mods;
    std::string error;
    if (!Gb_FetchList(mods, error)) return Strings(env, { "error\t" + Clean(error) });
    std::lock_guard lk(s_mutex);
    std::vector<std::string> rows;
    for (GbMod& m : mods)
    {
        // details already fetched are kept
        auto it = s_gb.find(m.id);
        if (it != s_gb.end() && it->second.details) m = it->second;
        s_gb[m.id] = m;
        rows.push_back(std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}", m.id, Clean(m.name), Clean(m.author),
                                   Clean(m.category), Clean(m.version), Clean(m.summary), Clean(m.thumb), m.added, m.likes,
                                   m.downloads, Clean(m.url)));
    }
    return Strings(env, rows);
}

// A GameBanana mod's page: its text, images, files and which of them are installed
NATIVE(jobjectArray, gbDetails)(JNIEnv* env, jclass, jlong id)
{
    GbMod m;
    {
        std::lock_guard lk(s_mutex);
        auto it = s_gb.find((uint64_t)id);
        if (it == s_gb.end()) return Strings(env, { "error\tthis mod isn't in the list; reload it" });
        m = it->second;
    }
    std::string error;
    if (!m.details && !Gb_FetchDetails(m, error)) return Strings(env, { "error\t" + Clean(error) });
    std::lock_guard lk(s_mutex);
    s_gb[(uint64_t)id] = m;
    std::vector<std::string> rows;
    // (the text keeps its line breaks, as carriage returns)
    std::string text = m.text;
    std::replace(text.begin(), text.end(), '\n', '\r');
    rows.push_back("text\t" + text);
    for (const std::string& image : m.images) rows.push_back("image\t" + Clean(image));
    for (const GbFile& f : m.files)
        rows.push_back(std::format("file\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}", f.id, Clean(f.name), f.size, f.added, Clean(f.version),
                                   f.archived ? 1 : 0, f.clean ? 1 : 0, Clean(f.description)));
    for (const InstalledMod& r : ModInstall_Records(ModsDir()))
        if (r.modId == m.id) rows.push_back(std::format("installed\t{}", r.fileId));
    return Strings(env, rows);
}

// Downloads one file of a GameBanana mod and installs it
NATIVE(jobjectArray, gbInstall)(JNIEnv* env, jclass, jlong modId, jlong fileId)
{
    GbMod mod;
    GbFile file;
    fs::path target;
    {
        std::lock_guard lk(s_mutex);
        auto it = s_gb.find((uint64_t)modId);
        if (it == s_gb.end()) return Strings(env, { "0", "This mod isn't known; open its page again." });
        auto f = std::find_if(it->second.files.begin(), it->second.files.end(),
                              [&](const GbFile& one) { return one.id == (uint64_t)fileId; });
        if (f == it->second.files.end()) return Strings(env, { "0", "This file isn't known; open the mod's page again." });
        mod = it->second;
        file = *f;
        s_progress.done = 0;
        s_progress.total = file.size;
        s_progress.cancel = false;
        // .download/<file id>_<the file name with only safe characters>
        fs::path dir = ModsDir() / ".download";
        std::error_code ec;
        fs::create_directories(dir, ec);
        std::string safe = file.name;
        for (char& c : safe)
        {
            bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
            if (!ok) c = '_';
        }
        target = dir / P(std::format("{}_{}", file.id, safe));
    }
    InstallSource src;
    src.modId = mod.id;
    src.fileId = file.id;
    src.name = mod.name;
    src.author = mod.author;
    src.version = file.version.empty() ? mod.version : file.version;
    src.fileName = file.name;
    src.fileAdded = file.added;

    // at most twice the listed size (and a little), so a wrong size can't fill the phone
    uint64_t cap = file.size ? std::min<uint64_t>(kHttpMaxDownload, file.size * 2 + (1 << 20)) : kHttpMaxDownload;
    LOG_INFO("mods: downloading {} ({}, {} bytes)", mod.name, file.name, file.size);
    std::string error;
    InstallResult res;
    bool fine = Http_Download(file.url, target, error, &s_progress, cap);
    if (!fine)
        res.message = std::format("The download failed: {}", error);
    else if (file.md5.size() == 32)
    {
        // checked against the MD5 GameBanana lists for it
        uint8_t digest[16];
        std::string hex;
        if (Md5_File(target, digest))
            for (uint8_t b : digest) hex += std::format("{:02x}", b);
        if (hex != Lower(file.md5))
        {
            fine = false;
            res.message = "The download is damaged; try again.";
        }
    }
    std::lock_guard lk(s_mutex);
    if (fine) res = InstallArchive(target, src);
    if (res.needsImage)
        s_retry = { target, src, true };
    else
        Drop(target, true);
    return Strings(env, Finish(res));
}

// { bytes done, bytes in all (0: unknown) } of the download or install under way
NATIVE(jlongArray, modsProgress)(JNIEnv* env, jclass)
{
    jlong values[2] = { (jlong)s_progress.done.load(), (jlong)s_progress.total.load() };
    jlongArray out = env->NewLongArray(2);
    if (out) env->SetLongArrayRegion(out, 0, 2, values);
    return out;
}

NATIVE(void, modsCancel)(JNIEnv*, jclass) { s_progress.cancel = true; }

// ---- Gecko codes (the release modsOpen chose)

// The game's Gecko codes, one row each
NATIVE(jobjectArray, geckoList)(JNIEnv* env, jclass)
{
    std::lock_guard lk(s_mutex);
    std::vector<std::string> rows;
    for (const GeckoListCode& c : GeckoList_ParseIni(ReadFile(GeckoFile())))
    {
        std::string notes;
        // joined with \r, which goes in only once there is text (leading empty notes add nothing)
        for (const std::string& note : c.notes) notes += (notes.empty() ? "" : "\r") + Clean(note);
        rows.push_back(std::format("{}\t{}\t{}\t{}\t{}\t{}", Clean(c.name), Clean(c.creator), c.enabled ? 1 : 0, notes,
                                   c.NeedsValues() ? 1 : 0, c.HasAssembly() ? 1 : 0));
    }
    return Strings(env, rows);
}

// Turns a code on or off ("" when saved, else why not)
NATIVE(jstring, geckoSet)(JNIEnv* env, jclass, jint index, jboolean on)
{
    std::lock_guard lk(s_mutex);
    std::string original = ReadFile(GeckoFile());
    std::vector<GeckoListCode> codes = GeckoList_ParseIni(original);
    std::string error;
    if (index >= 0 && (size_t)index < codes.size())
    {
        codes[(size_t)index].enabled = on != JNI_FALSE;
        WriteGecko(original, codes, error);
    }
    return Android_NewString(env, error);
}

// Downloads the game's codes from the code database and adds them to its list
NATIVE(jobjectArray, geckoDownload)(JNIEnv* env, jclass)
{
    std::string id;
    {
        std::lock_guard lk(s_mutex);
        id = s_release;
    }
    std::string body, error;
    if (!Http_Get(std::string(kGeckoDownloadUrl) + id, body, error))
    {
        std::string message = error.find("status 404") != std::string::npos
                                  ? std::format("The code database has no codes for {}.", id)
                                  : std::format("The codes couldn't be downloaded: {}", error);
        return Strings(env, { "0", message });
    }
    std::vector<GeckoListCode> got;
    if (!GeckoList_ParseDownload(body, id, got, error))
        return Strings(env, { "0", std::format("The downloaded codes couldn't be read: {}", error) });
    std::lock_guard lk(s_mutex);
    std::string original = ReadFile(GeckoFile());
    std::vector<GeckoListCode> codes = GeckoList_ParseIni(original);
    int added = 0, updated = 0;
    GeckoList_Merge(codes, got, added, updated);
    error.clear();
    if ((added || updated) && !WriteGecko(original, codes, error)) return Strings(env, { "0", error });
    LOG_INFO("gecko: {} codes downloaded for {} ({} new, {} updated)", got.size(), id, added, updated);
    return Strings(env, { "1", std::format("{} codes downloaded: {} new, {} updated. New codes start off.", got.size(), added,
                                           updated) });
}
