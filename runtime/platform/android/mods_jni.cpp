// SPDX-License-Identifier: GPL-2.0-only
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

std::string U8(const fs::path& p)
{
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

fs::path P(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

// (tabs and line breaks would split the rows)
std::string Clean(std::string s)
{
    for (char& c : s)
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return s;
}

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
    return s;
}

std::mutex s_lock;                       // the calls come from the app's UI and worker threads
std::string s_release;                   // the release the screen is for
std::string s_dataDir;
std::vector<ModInfo> s_mods;             // as last scanned, in load order
std::map<uint64_t, GbMod> s_gb;          // GameBanana mods by id, as last fetched
HttpProgress s_progress;                 // a download under way

// The release's game is the current one, with its own settings (as the hub when it is picked):
// its mods folder, config.ini [Mods] and Gecko list. No game code is needed for this.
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

void Scan() { s_mods = Mods_Scan(Mods_Roots(g_config.modsDir), g_config.mods, s_release); }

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

// an install's outcome as [1 if ok, the message, "image" when the disc image is needed]; the
// variants of one mod: only the first is on
std::vector<std::string> Finish(const InstallResult& res)
{
    std::string msg = res.message;
    for (auto& n : res.notes) msg += "\n" + n;
    if (res.needsImage) return { "0", msg, "image" };
    if (res.ok)
    {
        for (size_t i = 1; i < res.modFolders.size(); i++)
        {
            std::erase_if(g_config.mods, [&](const ModSetting& m) { return Lower(m.folder) == Lower(res.modFolders[i]); });
            g_config.mods.push_back({ res.modFolders[i], false });
        }
        Scan();
        SaveOrder();
    }
    return { res.ok ? "1" : "0", msg };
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

bool WriteGecko(const std::string& original, const std::vector<GeckoListCode>& codes, std::string& error)
{
    std::error_code ec;
    fs::create_directories(GeckoFile().parent_path(), ec);
    fs::path tmp = GeckoFile();
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << GeckoList_WriteIni(original, codes);
        if (!f)
        {
            error = "Couldn't write " + U8(GeckoFile());
            return false;
        }
    }
    fs::rename(tmp, GeckoFile(), ec);
    if (ec) error = "Couldn't write " + U8(GeckoFile()) + ": " + ec.message();
    return !ec;
}
}   // namespace

#define NATIVE(ret, name) extern "C" JNIEXPORT ret JNICALL Java_io_github_flankrat_recomparch_NativeLibrary_##name

// The release's installed mods, in load order: "<folder>\t<title>\t<author>\t<version>\t
// <description>\t<1 on>\t<1 for this release>\t<files>\t<code kind: asset|code|hybrid>\t
// <GameBanana mod id or 0>", then "dir\t<the mods folder>" and "code\t<code mods on>\t<1 if the
// game's code is built with exactly those>"
NATIVE(jobjectArray, modsOpen)(JNIEnv* env, jclass, jstring releaseId, jstring dataDir)
{
    std::lock_guard lk(s_lock);
    if (!Select(Str(env, releaseId))) return Strings(env, {});
    s_dataDir = Str(env, dataDir);
    Scan();
    std::vector<InstalledMod> records = ModInstall_Records(ModsDir());
    std::vector<std::string> rows;
    std::vector<std::pair<std::string, std::string>> codeSet;   // the code mods that are on
    for (const ModInfo& m : s_mods)
    {
        uint64_t gb = 0;
        for (auto& r : records)
            for (auto& f : r.mods)
                if (Lower(f) == Lower(m.folder)) gb = r.modId;
        CodeModInfo code = CodeMods_Scan(m.dir);
        if (code.HasCode() && m.enabled && m.forRelease) codeSet.push_back({ m.folder, code.fingerprint });
        rows.push_back(std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}", Clean(m.folder), Clean(m.title), Clean(m.author),
                                   Clean(m.version), Clean(m.description), m.enabled ? 1 : 0, m.forRelease ? 1 : 0, m.fileCount,
                                   code.Kind(), gb));
    }
    rows.push_back("dir\t" + Clean(U8(ModsDir())));
    std::error_code ec;
    bool built = Game_Current() && fs::exists(GameDll_PathFor(*Game_Current(), CodeMods_ProfileIdOf(codeSet)), ec);
    rows.push_back(std::format("code\t{}\t{}", codeSet.size(), built ? 1 : 0));
    return Strings(env, rows);
}

// A mod on or off, saved at once (the game loads it the next time it starts)
NATIVE(void, modsSetEnabled)(JNIEnv* env, jclass, jstring folder, jboolean on)
{
    std::lock_guard lk(s_lock);
    std::string f = Str(env, folder);
    for (auto& m : s_mods)
        if (m.folder == f) m.enabled = on;
    SaveOrder();
}

// A mod one place up (-1) or down (+1) in the load order (higher wins)
NATIVE(void, modsMove)(JNIEnv* env, jclass, jstring folder, jint by)
{
    std::lock_guard lk(s_lock);
    std::string f = Str(env, folder);
    for (int i = 0; i < (int)s_mods.size(); i++)
        if (s_mods[i].folder == f)
        {
            int j = i + by;
            if (j >= 0 && j < (int)s_mods.size()) std::swap(s_mods[i], s_mods[j]);
            break;
        }
    SaveOrder();
}

// Removes a mod's folder (deleted: a phone has no recycle bin): "" or why not
NATIVE(jstring, modsRemove)(JNIEnv* env, jclass, jstring folder)
{
    std::lock_guard lk(s_lock);
    std::string message;
    bool ok = ModInstall_RemoveFolder(Targets(), Str(env, folder), message);
    Scan();
    SaveOrder();
    return Android_NewString(env, ok ? "" : message.c_str());
}

// Installs a mod archive the player picked (zip, 7z, RAR; the app's copy of it, removed after;
// blocks): [1 if ok, what happened, "image" when it needs the game's disc image (modsRetry)]
NATIVE(jobjectArray, modsInstallFile)(JNIEnv* env, jclass, jstring path, jstring name)
{
    std::lock_guard lk(s_lock);
    InstallSource src;
    src.name = Str(env, name);
    src.fileName = src.name;
    s_progress.done = 0;
    s_progress.total = 0;
    s_progress.cancel = false;
    LOG_INFO("mods: installing {} from a file", src.name);
    fs::path file = P(Str(env, path));
    InstallResult res = InstallArchive(file, src);
    if (res.needsImage) s_retry = { file, src, true };
    else Drop(file, true);
    return Strings(env, Finish(res));
}

// The last install again, with the game's disc image the player picked (a path the app can
// open) for its patch of the whole image (blocks): as modsInstallFile
NATIVE(jobjectArray, modsRetry)(JNIEnv* env, jclass, jstring imagePath)
{
    std::lock_guard lk(s_lock);
    Retry r = s_retry;
    s_retry = {};
    if (r.archive.empty()) return Strings(env, { "0", "Nothing to install again." });
    std::string image = Str(env, imagePath);
    // (the image must be of this game: the patch would make something else of another one)
    std::string id = Install_GameId(P(image));
    if (id != s_release)
    {
        s_retry = r;
        return Strings(env, { "0", id.empty() ? "That file isn't a GameCube or Wii disc image." :
                                                "That disc image is " + id + ", not " + s_release + ".", "image" });
    }
    s_progress.done = 0;
    s_progress.total = 0;
    s_progress.cancel = false;
    LOG_INFO("mods: installing {} again with the disc image", r.src.name);
    InstallResult res = InstallArchive(r.archive, r.src, image);
    if (res.needsImage) s_retry = r;
    else Drop(r.archive, r.deleteAfter);
    return Strings(env, Finish(res));
}

// The install that waits for the disc image isn't wanted after all
NATIVE(void, modsRetryCancel)(JNIEnv*, jclass)
{
    std::lock_guard lk(s_lock);
    if (!s_retry.archive.empty()) Drop(s_retry.archive, s_retry.deleteAfter);
    s_retry = {};
}

// ---- GameBanana

// The game's mods on GameBanana, newest first (blocks): "<id>\t<name>\t<author>\t<category>\t
// <version>\t<summary>\t<thumbnail url>\t<added>\t<likes>\t<downloads>\t<page url>"; or one row
// "error\t<why>" ("error\t" with nothing: the game has no GameBanana page)
NATIVE(jobjectArray, gbList)(JNIEnv* env, jclass)
{
    std::vector<GbMod> mods;
    std::string error;
    if (!GameBanana_GameId()) return Strings(env, { "error\t" });
    if (!Gb_FetchList(mods, error)) return Strings(env, { "error\t" + Clean(error) });
    std::lock_guard lk(s_lock);
    std::vector<std::string> rows;
    for (auto& m : mods)
    {
        if (auto it = s_gb.find(m.id); it != s_gb.end() && it->second.details) m = it->second;
        s_gb[m.id] = m;
        rows.push_back(std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}", m.id, Clean(m.name), Clean(m.author), Clean(m.category),
                                   Clean(m.version), Clean(m.summary), Clean(m.thumb), m.added, m.likes, m.downloads, Clean(m.url)));
    }
    return Strings(env, rows);
}

// One mod's description, screenshots and files (blocks): "text\t<description, \n as \r>",
// "image\t<url>" each, "file\t<id>\t<name>\t<bytes>\t<added>\t<version>\t<1 archived>\t<1 clean>\t
// <description>" each (newest first), "installed\t<file id>" if it is installed; or "error\t<why>"
NATIVE(jobjectArray, gbDetails)(JNIEnv* env, jclass, jlong id)
{
    GbMod m;
    {
        std::lock_guard lk(s_lock);
        auto it = s_gb.find((uint64_t)id);
        if (it == s_gb.end()) return Strings(env, { "error\tunknown mod" });
        m = it->second;
    }
    std::string error;
    if (!m.details && !Gb_FetchDetails(m, error)) return Strings(env, { "error\t" + Clean(error) });
    std::lock_guard lk(s_lock);
    s_gb[m.id] = m;
    std::string text = m.text;
    for (char& c : text)
        if (c == '\n') c = '\r';
    std::vector<std::string> rows = { "text\t" + std::string(text.begin(), text.end()) };
    for (auto& i : m.images) rows.push_back("image\t" + Clean(i));
    for (auto& f : m.files)
        rows.push_back(std::format("file\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}", f.id, Clean(f.name), f.size, f.added, Clean(f.version),
                                   f.archived ? 1 : 0, f.clean ? 1 : 0, Clean(f.description)));
    for (auto& r : ModInstall_Records(ModsDir()))
        if (r.modId == m.id) rows.push_back(std::format("installed\t{}", r.fileId));
    return Strings(env, rows);
}

// Downloads one of a mod's files and installs it (blocks; gbProgress while it runs): [1 if ok,
// what happened]
NATIVE(jobjectArray, gbInstall)(JNIEnv* env, jclass, jlong modId, jlong fileId)
{
    GbMod m;
    GbFile f;
    {
        std::lock_guard lk(s_lock);
        auto it = s_gb.find((uint64_t)modId);
        if (it == s_gb.end()) return Strings(env, { "0", "Unknown mod." });
        m = it->second;
        auto ft = std::find_if(m.files.begin(), m.files.end(), [&](const GbFile& x) { return x.id == (uint64_t)fileId; });
        if (ft == m.files.end()) return Strings(env, { "0", "Unknown file." });
        f = *ft;
        s_progress.done = 0;
        s_progress.total = f.size;
        s_progress.cancel = false;
    }
    InstallSource src;
    src.modId = m.id;
    src.fileId = f.id;
    src.name = m.name;
    src.author = m.author;
    src.version = f.version.empty() ? m.version : f.version;
    src.fileName = f.name;
    src.fileAdded = f.added;
    fs::path dir = ModsDir() / ".download";
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::string safe;
    for (char c : f.name) safe += isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-' ? c : '_';
    fs::path file = dir / std::format("{}_{}", f.id, safe);
    // at most twice the size GameBanana lists (the checksum catches the rest)
    uint64_t maxBytes = f.size ? std::min(kHttpMaxDownload, f.size * 2 + (1 << 20)) : kHttpMaxDownload;
    LOG_INFO("mods: installing {} from GameBanana ({}, {} bytes)", m.name, f.name, f.size);
    std::string error;
    InstallResult res;
    if (!Http_Download(f.url, file, error, &s_progress, maxBytes))
        res.message = std::format("The download of {} failed: {}", m.name, error);
    else
    {
        bool md5ok = true;
        if (f.md5.size() == 32)
        {
            uint8_t d[16];
            std::string hex;
            if (Md5_File(file, d))
                for (uint8_t b : d) hex += std::format("{:02x}", b);
            md5ok = hex == Lower(f.md5);
        }
        if (!md5ok) res.message = std::format("The download of {} is damaged (its checksum differs); try again.", m.name);
        else
        {
            std::lock_guard lk(s_lock);
            res = InstallArchive(file, src);
        }
    }
    std::lock_guard lk(s_lock);
    if (res.needsImage) s_retry = { file, src, true };   // (kept for modsRetry)
    else Drop(file, true);
    return Strings(env, Finish(res));
}

// [bytes so far, bytes in all (0 while unknown)] of the download or install under way
NATIVE(jlongArray, modsProgress)(JNIEnv* env, jclass)
{
    jlong v[2] = { (jlong)s_progress.done.load(), (jlong)s_progress.total.load() };
    jlongArray a = env->NewLongArray(2);
    env->SetLongArrayRegion(a, 0, 2, v);
    return a;
}

NATIVE(void, modsCancel)(JNIEnv*, jclass) { s_progress.cancel = true; }

// ---- Gecko codes (the release modsOpen chose)

// The game's Gecko codes: "<name>\t<creator>\t<1 on>\t<notes, \r between>\t<1 needs a value>\t
// <1 needs a build (assembly)>"
NATIVE(jobjectArray, geckoList)(JNIEnv* env, jclass)
{
    std::lock_guard lk(s_lock);
    std::vector<std::string> rows;
    for (const GeckoListCode& c : GeckoList_ParseIni(ReadFile(GeckoFile())))
    {
        std::string notes;
        for (auto& n : c.notes) notes += (notes.empty() ? "" : "\r") + Clean(n);
        rows.push_back(std::format("{}\t{}\t{}\t{}\t{}\t{}", Clean(c.name), Clean(c.creator), c.enabled ? 1 : 0, notes,
                                   c.NeedsValues() ? 1 : 0, c.HasAssembly() ? 1 : 0));
    }
    return Strings(env, rows);
}

// A code on or off by its place in the list: "" or why it couldn't be saved
NATIVE(jstring, geckoSet)(JNIEnv* env, jclass, jint index, jboolean on)
{
    std::lock_guard lk(s_lock);
    std::string original = ReadFile(GeckoFile()), error;
    std::vector<GeckoListCode> codes = GeckoList_ParseIni(original);
    if (index >= 0 && index < (int)codes.size())
    {
        codes[index].enabled = on;
        WriteGecko(original, codes, error);
    }
    return Android_NewString(env, error.c_str());
}

// Downloads the game's codes from the code database, as Dolphin's "Download Codes" (blocks):
// [1 if ok, what happened]
NATIVE(jobjectArray, geckoDownload)(JNIEnv* env, jclass)
{
    std::string id;
    {
        std::lock_guard lk(s_lock);
        id = s_release;
    }
    std::string body, error;
    if (!Http_Get(kGeckoDownloadUrl + id, body, error))
    {
        bool none = error.find("status 404") != std::string::npos;   // (no codes for the game)
        return Strings(env, { "0", none ? "The code database has no codes for " + id + "." : "Couldn't download codes: " + error });
    }
    std::vector<GeckoListCode> got;
    if (!GeckoList_ParseDownload(body, id, got, error)) return Strings(env, { "0", "Couldn't use the download: " + error + "." });
    std::lock_guard lk(s_lock);
    std::string original = ReadFile(GeckoFile());
    std::vector<GeckoListCode> codes = GeckoList_ParseIni(original);
    int added = 0, updated = 0;
    GeckoList_Merge(codes, got, added, updated);
    if ((added || updated) && !WriteGecko(original, codes, error)) return Strings(env, { "0", error });
    LOG_INFO("Gecko: downloaded {} codes for {} ({} new, {} updated)", got.size(), id, added, updated);
    return Strings(env, { "1", std::format("{} codes in the database: {} new, {} updated. New codes start turned off.", got.size(),
                                           added, updated) });
}
