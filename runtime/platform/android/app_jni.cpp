// SPDX-License-Identifier: GPL-3.0-or-later
// The app's own screens' calls (NativeLibrary, the app's main process; the game runs in its
// ":game" process, jni.cpp): the installed games, installing one from a disc image with nod, the
// Wii common key, and a game's code library. The same functions the desktop hub uses, on the
// app's folder (android.h Android_AppDir).
#include "../../install/tested_games.h"
#include "android.h"
#include "../../achievements/achievements.h"
#include "../../config.h"
#include "../../consoles.h"
#include "../../crash_report.h"
#include "../../external.h"
#include "../../cpu/build_queue.h"
#include "../../cpu/game_build.h"
#include "../../cpu/game_dll.h"
#include "../../cpu/ppc_context.h"
#include "../../game.h"
#include "../../game_folder.h"
#include "../../gecko/gecko.h"
#include "../../gx/graphics_mods.h"
#include "../../gx/postprocess.h"
#include "../../install/game_file.h"
#include "../../install/install.h"
#include "../../install/local_games.h"
#include "../../install/releases.h"
#include "../../install/wii_key.h"
#include "../../log.h"
#include "../../mods/code_mods.h"
#include "../../platform/platform.h"
#include "../../region.h"
#include "../../report_send.h"
#include "../../save_export.h"
#include "../../save_import.h"
#include "../../ui/game_art.h"
#include "../../ui/game_status.h"

#include <jni.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <sstream>

namespace fs = std::filesystem;

namespace
{
InstallProgress s_progress;

std::string Str(JNIEnv* env, jstring s)
{
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out = c ? c : "";
    if (c) env->ReleaseStringUTFChars(s, c);
    return out;
}

std::string U8(const fs::path& p)
{
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

fs::path P(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

// What every list of games says about one, the hub's too (ui/game_status.h): "its console's id
// (consoles.h) \t that console's name \t status \t compatibility \t 1 if it runs well"
std::string StatusColumns(const GameInfo* game, const std::string& id, const GameStatus& s)
{
    const std::string console = GameStatus_Console(game, id);
    return std::format("{}\t{}\t{}\t{}\t{}", console, console.empty() ? "" : Console_Name(console.c_str()), s.status, s.compat,
                       GameStatus_RunsWell(s.compat) ? 1 : 0);
}
}   // namespace

#define NATIVE(ret, name) extern "C" JNIEXPORT ret JNICALL Java_io_github_flankrat_recomparch_NativeLibrary_##name

// Every installed game: "data folder \t game folder name \t release ID \t title \t release name
// \t code library path \t 1 if the code library is there \t 1 if experimental \t 1 if code mods
// are on whose build isn't there yet (the plain game still plays) \t for an experimental game
// we have tried, what we saw: plays / runs / problem, else "" \t that in a sentence or two
// (install/tested_games.h) \t the console family that plays it: "" (GameCube/Wii, this
// library), or "x360" / "xbox", a family in a library of its own (external.h: its "code library"
// is that library, built on the phone with the Xbox 360 build kit or built on a PC and imported)
// \t (another console's game) "1" if this app's kit builds it here (External_KitBuilds) \t "1"
// if the library there wasn't built by this app's kit (an older kit, or imported:
// External_Outdated) \t" and what the hub's list says about it (StatusColumns)
NATIVE(jobjectArray, listGames)(JNIEnv* env, jclass)
{
    LocalGames_SetHubDir(Android_AppDir());   // (experimental games: games/ in the app's folder)
    LocalGames_Rescan();
    std::vector<std::string> rows;
    for (const fs::path& data : GameFolder_FindInstalls(Android_AppDir() / "game"))
    {
        std::string id = Release_InstalledId(data);
        const GameRelease* r = Release_Find(id);
        if (!r || !r->gameInfo) continue;
        if (Game_IsExternal(r->gameInfo))
        {
            // another console's game (the Xbox 360, batch 12): its family library is its code,
            // games/<Name>/game_code/<game>.so (built here, tools/build_xbox_code.py, or imported),
            // else a developer's <app>/cores/x360/<program's name>/recomparch_x360.so
            const fs::path family = External_FamilyPath(*r->gameInfo);
            std::error_code fec;
            const std::string console = r->gameInfo->core && std::strcmp(r->gameInfo->core, "core_x360") == 0 ? "x360" : "xbox";
            const bool built = fs::is_regular_file(family, fec), outdated = External_Outdated(*r->gameInfo);
            rows.push_back(std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}", U8(data),
                                       r->gameInfo->folder ? r->gameInfo->folder : "", id, r->gameInfo->title, r->name,
                                       U8(family), built ? 1 : 0, 0, 0, "", "", console,
                                       External_KitBuilds(*r->gameInfo) ? 1 : 0, outdated ? 1 : 0,
                                       StatusColumns(r->gameInfo, id, GameStatus_Installed(r->gameInfo, id, built, built && outdated))));
            continue;
        }
        fs::path code = GameDll_PathFor(*r->gameInfo, "");
        std::error_code ec;
        // the code mods that are on (the game's own settings and mods folder): their build
        Game_SetCurrent(r->gameInfo);
        GameFolder_UseSettings(*r->gameInfo);
        std::vector<fs::path> codeMods = CodeMods_EnabledDirs(id);
        bool modsBuilt = !codeMods.empty() && fs::exists(GameDll_Path(*r->gameInfo, codeMods), ec);
        bool modsUnbuilt = !codeMods.empty() && !modsBuilt;
        // (playable with either build: the game loads the one with its code mods when it's there)
        bool built = fs::exists(code, ec) || modsBuilt;
        // a disc without a recipe that we have tried: what we saw (the tested-games list)
        const TestedGame* tested = r->gameInfo->experimental ? TestedGames_Find(id) : nullptr;
        const char* testedStatus = !tested ? ""
                                   : tested->status == TestedStatus::Plays ? "plays"
                                   : tested->status == TestedStatus::Runs  ? "runs"
                                                                           : "problem";
        rows.push_back(std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t\t0\t0\t{}", U8(data),
                                   r->gameInfo->folder ? r->gameInfo->folder : "", id, r->gameInfo->title, r->name,
                                   U8(code), built ? 1 : 0, r->gameInfo->experimental ? 1 : 0, modsUnbuilt ? 1 : 0,
                                   testedStatus, tested ? TestedGames_Text(*tested) : std::string(),
                                   StatusColumns(r->gameInfo, id, GameStatus_Installed(r->gameInfo, id, built, false))));
    }
    jobjectArray out = env->NewObjectArray((jsize)rows.size(), env->FindClass("java/lang/String"), nullptr);
    for (jsize i = 0; i < (jsize)rows.size(); i++)
    {
        jstring s = Android_NewString(env, rows[i].c_str());
        env->SetObjectArrayElement(out, i, s);
        env->DeleteLocalRef(s);
    }
    return out;
}

// Installs the game on the disc image (a path the app can open: /proc/self/fd/<n> for a file
// the player picked, which Android calls `name`: install/game_file.h) into its folder; blocks (the app's worker thread). "" when it worked,
// else why not ("key-<n>: ..." when it needs a key of the player's first: player_key.h PlayerKey n)
NATIVE(jstring, installDisc)(JNIEnv* env, jclass, jstring imagePath, jstring name)
{
    fs::path image = P(Str(env, imagePath));
    GameFile_Named named(image, Android_Utf8(env, name));
    LocalGames_SetHubDir(Android_AppDir());
    s_progress.done = 0;
    s_progress.total = 0;   // (not its cancel: installBegin)
    // (a file of gigabytes is read through for its ID: the bar runs once for that and once for the copy)
    std::error_code sizeError;
    if (const uint64_t whole = fs::file_size(image, sizeError); !sizeError) s_progress.total = whole;
    std::string id = Install_GameId(image, &s_progress.done, &s_progress.cancel), error;
    const GameRelease* r = id.empty() ? nullptr : Release_Find(id);
    if (id.empty() && s_progress.cancel) error = "canceled";
    else if (id.empty())
    {
        // (its contents say what it is, whatever it is called)
        const GameFileKind kind = GameFile_Kind(image);
        const std::string why = " (" + Install_OpenError(image) + ").";
        if (!kind.console) error = "That file isn't a game of a console this app plays, or it is damaged" + why;
        else if (!Console_Find(kind.console)) error = std::format("That is a {} game. This version of the app doesn't play those.", kind.name);
        else error = std::format("That is a {} disc image, but it can't be read", kind.name) + why;
    }
    else
    {
        // a disc without a recipe here installs as an experimental game, as in the desktop hub
        // (install/local_games.h): its recipe is worked out when its code is built
        std::string title = r && r->gameInfo ? r->gameInfo->title : Install_GameTitle(image);
        fs::path dest = GameFolder_InstallDir(id, Android_AppDir() / "game", title);
        LOG_INFO("Android: installing {} into {}{}", id, U8(dest), r ? "" : " (experimental)");
        InstallResult res = Install_Run(image, dest, s_progress, error, true);
        if (res == InstallResult::Ok)
        {
            error.clear();
            LocalGames_Rescan();   // (an experimental game is found from its install)
        }
        else if (error.empty()) error = "The installation failed (" + std::to_string((int)res) + ").";
    }
    // (also of a file whose ID can't be read without the key: a Wii disc)
    if (PlayerKey which; !error.empty() && PlayerKey_IsMissingError(error, &which))
        error = std::format("key-{}: {}", (int)which, id.empty() ? Install_OpenError(image) : error);
    if (!error.empty()) LOG_WARN("Android: install: {}", error);
    return Android_NewString(env, error.c_str());
}

// [bytes written, bytes in all (0 while unknown)]
NATIVE(jlongArray, installProgress)(JNIEnv* env, jclass)
{
    jlong v[2] = { (jlong)s_progress.done.load(), (jlong)s_progress.total.load() };
    jlongArray a = env->NewLongArray(2);
    env->SetLongArrayRegion(a, 0, 2, v);
    return a;
}

// Before the first of the games installed in a row. A Cancel counts from here on, also one pressed while
// the next file is only being opened: installDisc itself doesn't clear it
NATIVE(void, installBegin)(JNIEnv*, jclass)
{
    s_progress.done = 0;
    s_progress.total = 0;
    s_progress.cancel = false;
}

NATIVE(void, installCancel)(JNIEnv*, jclass) { s_progress.cancel = true; }

// Whether the Kotlin side's key number is one of player_key.h's (it indexes the key table: never past its end)
static bool KnownKey(jint which) { return which >= 0 && (size_t)which < std::size(kPlayerKeys); }

// A checked key of the player's, kept: "" when saved, else why not
static std::string SaveKey(jint which, const KeyBytes& key)
{
    std::string error;
    const PlayerKey k = (PlayerKey)which;
    if (k == PlayerKey::Wii ? WiiKey_Save(key, error) : PlayerKey_Save(k, key, error)) error.clear();
    return error;
}

// A console key (player_key.h) from a file the player has (its 16 bytes, or a text file with it):
// "" when saved, else why not
NATIVE(jstring, setKeyFile)(JNIEnv* env, jclass, jint which, jstring path)
{
    KeyBytes key;
    std::string error;
    if (!KnownKey(which)) error = "This app doesn't know that key.";
    else if (!PlayerKey_ParseFile((PlayerKey)which, P(Str(env, path)), key))
    {
        error = PlayerKey_ParseMessage((PlayerKey)which, P(Str(env, path)));   // which line, or what it should hold
        if (error.empty()) error = "That file doesn't hold a key.";
    }
    else error = SaveKey(which, key);
    PlayerKey_Wipe(key.data(), key.size());
    return Android_NewString(env, error.c_str());
}

// A game's code library built elsewhere (for testing until the app builds it itself), copied to
// where the game loads it from: "" when done, else why not
NATIVE(jstring, importGameCode)(JNIEnv* env, jclass, jstring source, jstring codePath)
{
    fs::path to = P(Str(env, codePath));
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    fs::copy_file(P(Str(env, source)), to, fs::copy_options::overwrite_existing, ec);
    // an Xbox 360 library built elsewhere over one this app built: not this kit's build any more
    // (its <library>.stamp goes: external.h External_Imported; Build all offers to build it here)
    if (!ec)
    {
        fs::path stamp = to;
        stamp += ".stamp";
        std::error_code sec;
        fs::remove(stamp, sec);
    }
    return Android_NewString(env, ec ? ("Couldn't copy it: " + ec.message()).c_str() : "");
}

// ---- graphics mods (GraphicsModsActivity; gx/graphics_mods.h), of a release's game

namespace
{
// The release's game ID and its folder ("" when it isn't known)
bool ModGame(JNIEnv* env, jstring release, std::string& id, fs::path& folder)
{
    const GameRelease* r = Release_Find(Str(env, release));
    if (!r || !r->gameInfo) return false;
    id = r->gameId;
    folder = GameFolder_Of(*r->gameInfo);
    return true;
}
}   // namespace

NATIVE(jobjectArray, graphicsMods)(JNIEnv* env, jclass, jstring release)
{
    std::vector<std::string> rows;
    std::string id;
    fs::path folder;
    if (ModGame(env, release, id, folder))
        for (const GraphicsModInfo& m : GraphicsMods_List(id, folder))
        {
            // (no tabs or line breaks inside a field: they separate fields and rows)
            auto clean = [](std::string v) { for (char& c : v) if (c == '\t' || c == '\n' || c == '\r') c = ' '; return v; };
            rows.push_back(std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}", m.source, m.path, clean(m.title), clean(m.author),
                                       clean(m.description), m.enabled ? 1 : 0, clean(m.unsupported), m.nothingToDo ? 1 : 0));
        }
    jobjectArray out = env->NewObjectArray((jsize)rows.size(), env->FindClass("java/lang/String"), nullptr);
    for (jsize i = 0; i < (jsize)rows.size(); i++) env->SetObjectArrayElement(out, i, Android_NewString(env, rows[i].c_str()));
    return out;
}

NATIVE(jboolean, setGraphicsMod)(JNIEnv* env, jclass, jstring release, jstring source, jstring path, jboolean enabled)
{
    std::string id;
    fs::path folder;
    if (!ModGame(env, release, id, folder)) return false;
    return GraphicsMods_SetEnabled(id, folder, Str(env, source), Str(env, path), enabled);
}

// ---- the Save Manager (SaveManagerActivity, as the desktop hub's Tools > Save Manager)

namespace
{
// The installed GameCube and Wii games (save_import.h), with their saves folders: <game
// folder>/nand, as the games themselves use
std::vector<SaveImportGame> SaveGames()
{
    return SaveImport_Games(
        GameFolder_FindInstalls(Android_AppDir() / "game"),
        [](const std::string& id) -> std::string {
            const GameRelease* r = Release_Find(id);
            return r && r->gameInfo ? r->gameInfo->title : "";
        },
        [](const fs::path& install) -> fs::path {
            const GameRelease* r = Release_Find(Release_InstalledId(install));
            return (r && r->gameInfo ? GameFolder_Of(*r->gameInfo) : install.parent_path().parent_path()) / "nand";
        });
}
}   // namespace

// The installed games, a row each: "<game ID>\t<1 Wii, 0 GameCube>\t<title>\t<saves>" (saves:
// GameCube memory card saves, or the files of a Wii save; SaveImport_SaveCount)
NATIVE(jobjectArray, saveGames)(JNIEnv* env, jclass)
{
    std::vector<std::string> rows;
    for (const SaveImportGame& g : SaveGames())
        rows.push_back(std::format("{}\t{}\t{}\t{}", g.id, g.wii ? 1 : 0, g.title, SaveImport_SaveCount(g)));
    jobjectArray out = env->NewObjectArray((jsize)rows.size(), env->FindClass("java/lang/String"), nullptr);
    for (jsize i = 0; i < (jsize)rows.size(); i++) env->SetObjectArrayElement(out, i, Android_NewString(env, rows[i].c_str()));
    return out;
}

// Saves from a picked file (read through its descriptor, /proc/self/fd/<n>) or a folder the app
// copied the picked folder's saves into, each save into the installed game it's of
// (save_import.h SaveImport_All, as Dolphin's Memory Card Manager and Import Wii Save): what
// happened, one line each
NATIVE(jstring, importSave)(JNIEnv* env, jclass, jstring source, jboolean wii)
{
    SaveImportResult res = SaveImport_All(P(Str(env, source)), SaveGames(), wii, SaveImport_WaitingDir());
    std::string out = res.error;
    for (const std::string& l : res.lines) out += (out.empty() ? "" : "\n") + l;
    return Android_NewString(env, out.c_str());
}

// Saves out for other programs (save_export.h, Dolphin's user folder layout) into dest, a folder
// in the app's cache that SaveManagerActivity then copies to the folder the player picked (the
// core writes paths, not content:// documents): one game's (gameId), or with an empty gameId
// every game of the console wii says, with a memory card file per region for GameCube. What
// happened, one line each; it starts with "!" when nothing was exported.
NATIVE(jstring, exportSaves)(JNIEnv* env, jclass, jstring gameId, jboolean wii, jstring dest)
{
    const std::string id = Str(env, gameId);
    const std::vector<SaveImportGame> games = SaveGames();
    SaveExportResult res;
    if (id.empty())
        res = SaveExport_All(games, wii, P(Str(env, dest)));
    else
    {
        auto it = std::find_if(games.begin(), games.end(), [&](const SaveImportGame& g) { return g.id == id; });
        if (it == games.end())
            res.error = "That game isn't installed.";
        else
            res = SaveExport_Game(*it, P(Str(env, dest)));
    }
    std::string out = res.error.empty() ? "" : "!" + res.error;
    for (const std::string& l : res.lines) out += (out.empty() ? "" : "\n") + l;
    return Android_NewString(env, out.c_str());
}

// ---- the settings screens: config.ini as the desktop hub keeps it, the global settings in the
// app's folder and each game's own changes in games/<game>/config.ini (config.h layers)

namespace
{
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

// "section/key" -> value of config.ini text (section and key lower case)
std::map<std::string, std::string> Lines(const std::string& text)
{
    std::map<std::string, std::string> out;
    std::istringstream ss(text);
    std::string line, section;
    while (std::getline(ss, line))
    {
        if (line.empty() || line[0] == ';') continue;
        if (line[0] == '[')
        {
            section = line.substr(1, line.find(']') - 1);
            for (char& ch : section) ch = (char)tolower((unsigned char)ch);
            continue;
        }
        size_t eq = line.find(" = ");
        if (eq != std::string::npos) out[section + "/" + line.substr(0, eq)] = line.substr(eq + 3);
    }
    return out;
}

// the game a release ID belongs to, or null
const GameInfo* GameOf(const std::string& releaseId)
{
    const GameRelease* r = releaseId.empty() ? nullptr : Release_Find(releaseId);
    return r ? r->gameInfo : nullptr;
}
}   // namespace

// The settings in use for a settings screen: [config.ini text, the "section/key"s this page sets for
// itself, those that are set for its console, which it has unless it sets its own ('\n' between; both
// empty for the global ones)]
static jobjectArray SettingsInUse(JNIEnv* env)
{
    std::string own, consoles;
    if (Config_Layered())
    {
        auto mine = Lines(Config_Text(g_config)), below = Lines(Config_Text(Config_Below())), global = Lines(Config_Text(Config_Global()));
        std::ifstream file(P(Config_Path()), std::ios::binary);
        std::string held(std::istreambuf_iterator<char>(file), {});
        for (char& ch : held) ch = (char)tolower((unsigned char)ch);
        for (auto& [k, v] : mine)
        {
            if (k.starts_with("mods/") || k.starts_with("options/")) continue;
            // (a line the file holds is its own also when it says the same as the ones below. Which ones those are
            // is config.h's to say; it goes through the whole text for one line, so only those the file names are asked for)
            const size_t slash = k.find('/');
            const std::string section = "[" + k.substr(0, slash) + "]", key = k.substr(slash + 1);
            if (below[k] != v || (held.find(key) != std::string::npos && Config_LineIsOwn(section, key))) own += k + "\n";
            if (!Config_EditsConsole() && global[k] != below[k]) consoles += k + "\n";
        }
    }
    return Strings(env, { Config_Text(g_config), own, consoles });
}

// Makes the global settings (releaseId "") or that release's game's settings the ones in use
NATIVE(jobjectArray, settingsOpen)(JNIEnv* env, jclass, jstring releaseId)
{
    // (the global file first, also for a game: read again, as the game's process may have changed it)
    Config_Switch(U8(Platform_UserDir() / "config.ini"));   // (loads it; a first one is written with the defaults)
    if (const GameInfo* game = GameOf(Str(env, releaseId))) GameFolder_UseSettings(*game);
    return SettingsInUse(env);
}

// The same for a console's page (its id, consoles.h): what is set for every game of it
// (consoles/<id>.ini, there once something is), on top of the global settings
NATIVE(jobjectArray, settingsOpenConsole)(JNIEnv* env, jclass, jstring consoleId)
{
    const std::string global = U8(Platform_UserDir() / "config.ini");
    Config_Switch(global);
    const std::string id = Str(env, consoleId);
    if (const fs::path file = GameFolder_ConsoleSettings(id.c_str()); Console_Find(id) && !file.empty())
    {
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        Config_UseConsole(global, U8(file));
    }
    return SettingsInUse(env);
}

// One setting of those in use (settingsOpen), as its config.ini line, saved at once. False: it couldn't be
// written, and the settings in use are what they were (else a screen would show a value that is gone at
// the next start)
NATIVE(jboolean, settingsSet)(JNIEnv* env, jclass, jstring section, jstring key, jstring value)
{
    const Config before = g_config;
    Config_ParseText(std::format("[{}]\n{} = {}\n", Android_Utf8(env, section), Android_Utf8(env, key), Android_Utf8(env, value)), g_config);
    if (Config_Save()) return true;
    g_config = before;
    return false;
}

// A game's setting back to its console's or the global one (it leaves the game's config.ini). False: it
// couldn't be written, or there is no such setting
NATIVE(jboolean, settingsReset)(JNIEnv* env, jclass, jstring section, jstring key)
{
    // (through config.h, which also takes the line out of the file; writing the value below over it would leave it there)
    const std::string s = Android_Utf8(env, section), k = Android_Utf8(env, key);
    if (s != "gba") return Config_ResetLine("[" + s + "]", k);
    if (k == "bios") Config_ResetToGlobal(&g_config.gbaBios);   // (paths: not by their line)
    else if (k.size() == 4 && k.starts_with("rom") && k[3] >= '1' && k[3] <= '4') Config_ResetToGlobal(&g_config.gbaRom[k[3] - '1']);
    else return false;
    return Config_Save();   // (those two don't say whether they saved)
}

// The post-processing shaders to pick from (gx/postprocess.h: Dolphin's, built in, and the
// .glsl files in the app's shaders folder), for config.ini's post_processing_shader
NATIVE(jobjectArray, postProcessShaders)(JNIEnv* env, jclass) { return Strings(env, PostProcess_ShaderList()); }

// The names the game gives the 12 button bindings (config.ini [Input] jump ... pull_back), in
// their order: "<config.ini key>\t<the game's name for it>"
NATIVE(jobjectArray, bindActions)(JNIEnv* env, jclass, jstring releaseId)
{
    const GameInfo* game = GameOf(Str(env, releaseId));
    std::vector<std::string> rows;
    for (int i = 0; i < 12; i++)
        rows.push_back(std::format("{}\t{}", kBindActions[i], game && game->inputActions ? game->inputActions[i] : kBindActions[i]));
    return Strings(env, rows);
}

// ---- a game's options (its build's Gecko patches, gecko.h) and versions (presets). They
// come from its code library, so it is loaded here (Region_Select) as the desktop hub does.

// a build ended since gameSelect last looked: its library is read again, not the one from before
// the build (as the desktop hub does, launcher.cpp AfterBuilds)
static std::atomic<bool> s_builtSinceSelect{ false };

// "" when the release's options can be read (its code is there), else why not
NATIVE(jstring, gameSelect)(JNIEnv* env, jclass, jstring releaseId)
{
    std::string id = Str(env, releaseId), error;
    const GameInfo* game = GameOf(id);
    if (!game) error = "Not an installed game.";
    else
    {
        GameFolder_UseSettings(*game);
        const bool built = s_builtSinceSelect.exchange(false);
        if (built) GameDll_ForgetLoaded();
        if (built || !Region_Selected() || Region_Current().gameId != id) Region_Select(id, error);
        if (built && !error.empty()) s_builtSinceSelect = true;   // (looked at again next time)
    }
    return Android_NewString(env, error.c_str());
}

// "<index>\t<group>\t<name>\t<about>\t<credit>\t<1 if on>" for each option with a switch of its
// own (one that follows a setting, like Widescreen, is switched there)
NATIVE(jobjectArray, gameOptions)(JNIEnv* env, jclass)
{
    std::vector<std::string> rows;
    for (uint32_t i = 0; i < GameOptions_Count(); i++)
    {
        const PPCGameOption& o = GameOptions_Get(i);
        if (*o.setting) continue;
        rows.push_back(std::format("{}\t{}\t{}\t{}\t{}\t{}", i, o.group, o.name, o.about, o.credit, GameOptions_IsOn(i) ? 1 : 0));
    }
    return Strings(env, rows);
}

NATIVE(void, setGameOption)(JNIEnv*, jclass, jint index, jboolean on) { GameOptions_Set((uint32_t)index, on); }

// The versions: "<name>\t<about>" each, then the current one's index (-1: the player's own choice)
NATIVE(jobjectArray, gamePresets)(JNIEnv* env, jclass)
{
    std::vector<std::string> rows;
    for (uint32_t p = 0; p < GameOptions_PresetCount(); p++)
        rows.push_back(std::format("{}\t{}", GameOptions_GetPreset(p).name, GameOptions_GetPreset(p).about));
    rows.push_back(std::to_string(GameOptions_PresetCount() ? GameOptions_CurrentPreset() : -1));
    return Strings(env, rows);
}

NATIVE(void, applyPreset)(JNIEnv*, jclass, jint p) { GameOptions_ApplyPreset((uint32_t)p); }

// A console key typed or pasted in (32 hex digits; spaces allowed): "" when saved
NATIVE(jstring, setKeyText)(JNIEnv* env, jclass, jint which, jstring text)
{
    KeyBytes key;
    std::string error;
    if (!KnownKey(which)) error = "This app doesn't know that key.";
    else if (PlayerKey_FileOnly((PlayerKey)which)) error = "This key file can't be typed: choose the file.";   // (several or named values)
    else if (!PlayerKey_Parse((PlayerKey)which, Str(env, text), key)) error = std::format("That isn't a key: it needs {} hexadecimal digits (0-9, A-F).",
                                                                                           PlayerKey_Size((PlayerKey)which) * 2);
    else error = SaveKey(which, key);
    PlayerKey_Wipe(key.data(), key.size());
    return Android_NewString(env, error.c_str());
}

// Whether this app takes key files (RECOMP_PLAYER_KEYS): else its menu doesn't offer them
NATIVE(jboolean, takesKeys)(JNIEnv*, jclass) { return PlayerKey_Supported(); }

// Whether that key is saved
NATIVE(jboolean, haveKey)(JNIEnv*, jclass, jint which) { return KnownKey(which) && PlayerKey_Have((PlayerKey)which); }

// ---- building a game's code on the phone, as the desktop hub does (cpu/game_build.h): the
// build kit's scripts in the app's folder, its Python and clang/lld in the native library folder

namespace
{
std::mutex s_nativeLock;
fs::path s_nativeDir;
}   // namespace

fs::path Android_NativeDir()
{
    std::lock_guard lk(s_nativeLock);
    return s_nativeDir;
}

// The kit's programs and the environment its scripts run in (inherited by the build's
// processes): Python's home (its standard library, unpacked into the app's folder), the
// libraries Python's modules load (the native library folder), clang/lld as one program
// (tools/build_game_dll.py RECOMP_LLVM_DRIVER) with its headers, and a temporary folder
NATIVE(void, setBuildEnv)(JNIEnv* env, jclass, jstring nativeDir, jstring cacheDir)
{
    std::string native = Str(env, nativeDir), cache = Str(env, cacheDir), app = U8(Android_AppDir());
    {
        std::lock_guard lk(s_nativeLock);
        s_nativeDir = P(native);
    }
    setenv("PYTHONHOME", (app + "/python").c_str(), 1);
    setenv("PYTHONDONTWRITEBYTECODE", "", 0);
    setenv("PYTHONUTF8", "1", 1);
    setenv("LD_LIBRARY_PATH", native.c_str(), 1);
    setenv("RECOMP_LLVM_DRIVER", (native + "/libllvm.so").c_str(), 1);
    // (the Xbox 360 build kit's programs: libcmake.so, libninja.so, librexglue_codegen.so;
    // tools/android_cores.py)
    setenv("RECOMP_NATIVE_DIR", native.c_str(), 1);
    setenv("RECOMP_CLANG_RESOURCE_DIR", (app + "/llvm").c_str(), 1);
    setenv("TMPDIR", cache.c_str(), 1);
    setenv("HOME", app.c_str(), 1);
}

// Whether the game's code can be built here: "" or why not
NATIVE(jstring, buildAvailable)(JNIEnv* env, jclass)
{
    std::string why;
    if (GameBuild_Available(why)) why.clear();
    return Android_NewString(env, why.c_str());
}

// Starts building the release's game's code (the library the game loads): "" or why not
NATIVE(jstring, buildStart)(JNIEnv* env, jclass, jstring releaseId)
{
    std::string error;
    const GameInfo* game = GameOf(Str(env, releaseId));
    if (!game) error = "Not an installed game.";
    else
    {
        // with the code mods that are on in the game's own settings, as the desktop hub builds
        Game_SetCurrent(game);
        GameFolder_UseSettings(*game);
        if (GameBuild_Start(*game, error, CodeMods_EnabledDirs(Str(env, releaseId)))) error.clear();
    }
    return Android_NewString(env, error.c_str());
}

// The build's state: [running 0/1, step, steps, done, total, what it is doing, finished 0/1
// (once), ok 0/1, message, the log's path]; while Build all runs (cpu/build_queue.h) the queue's:
// running until the last game, finished once at the end, ok when none failed, then [the game
// being built, its number, how many, built, failed]
NATIVE(jobjectArray, buildPoll)(JNIEnv* env, jclass, jstring releaseId)
{
    if (BuildQueue_Active())
    {
        GameBuildState s;
        BuildQueueState q = BuildQueue_Poll(&s);
        if (s.finished) s_builtSinceSelect = true;
        std::string title = q.current >= 0 ? q.items[q.current].title : "";
        std::string failed;
        for (auto& it : q.items)
            if (it.state == BuildQueueItem::State::Failed) failed += std::string(failed.empty() ? "" : ", ") + it.title;
        std::string message = std::format("{} built, {} failed{}", q.built, q.failed, failed.empty() ? "" : " (" + failed + ")");
        return Strings(env, { q.active ? "1" : "0", std::to_string(s.step), std::to_string(s.steps), std::to_string(s.done),
                              std::to_string(s.total), s.text, q.finished ? "1" : "0", q.failed == 0 ? "1" : "0", message, "",
                              title, std::to_string(q.built + q.failed + 1), std::to_string(q.items.size()),
                              std::to_string(q.built), std::to_string(q.failed) });
    }
    GameBuildState s = GameBuild_Poll();
    if (s.finished) s_builtSinceSelect = true;
    const GameInfo* game = GameOf(Str(env, releaseId));
    return Strings(env, { s.running ? "1" : "0", std::to_string(s.step), std::to_string(s.steps), std::to_string(s.done),
                          std::to_string(s.total), s.text, s.finished ? "1" : "0", s.ok ? "1" : "0", s.message,
                          game ? U8(GameBuild_Log(*game)) : "" });
}

NATIVE(void, buildCancel)(JNIEnv*, jclass)
{
    if (BuildQueue_Active()) BuildQueue_Cancel();
    else GameBuild_Cancel();
}

// Build all: the installed games whose code needs building: "<release ID>\t<title>\t<why>"
// (reads each library's stamp: a worker thread)
NATIVE(jobjectArray, buildAllFind)(JNIEnv* env, jclass)
{
    LocalGames_SetHubDir(Android_AppDir());
    std::vector<BuildQueueItem> items = BuildQueue_Find(GameFolder_FindInstalls(Android_AppDir() / "game"));
    BuildQueue_CheckStamps(items);
    std::vector<std::string> rows;
    for (auto& it : items) rows.push_back(std::format("{}\t{}\t{}", it.releaseId, it.title, it.reason));
    return Strings(env, rows);
}

// Starts building these games one after another (BuildService follows it): "" or why not
NATIVE(jstring, buildAllStart)(JNIEnv* env, jclass, jobjectArray releaseIds)
{
    std::vector<std::string> wanted;
    for (jsize i = 0; i < env->GetArrayLength(releaseIds); i++)
    {
        auto s = (jstring)env->GetObjectArrayElement(releaseIds, i);
        wanted.push_back(Str(env, s));
        env->DeleteLocalRef(s);
    }
    std::vector<BuildQueueItem> items;
    for (auto& it : BuildQueue_Find(GameFolder_FindInstalls(Android_AppDir() / "game")))
        if (std::find(wanted.begin(), wanted.end(), it.releaseId) != wanted.end()) items.push_back(it);
    std::string error;
    if (items.empty()) error = "Nothing to build.";
    else if (BuildQueue_Start(items, error)) error.clear();
    return Android_NewString(env, error.c_str());
}

// ---- reports to the developers (report_send.h): the app shows a crash report and asks before
// sending it, as the desktop launcher does; nothing is sent without the player's Send

// The reports not sent or declined yet, newest first: "<folder>\t<kind>\t<what happened>\t
// <game>\t<when>\t<the files sending attaches, '|' between>"
NATIVE(jobjectArray, reportsPending)(JNIEnv* env, jclass)
{
    std::vector<std::string> rows;
    for (const PendingReport& r : ReportSend_Pending())
    {
        std::string files;
        for (const std::string& f : r.files) files += (files.empty() ? "" : "|") + f;
        auto clean = [](std::string s) { for (char& c : s) if (c == '\t' || c == '\n') c = ' '; return s; };
        rows.push_back(std::format("{}\t{}\t{}\t{}\t{}\t{}", U8(r.dir), r.kind, clean(r.what), clean(r.game), clean(r.when), files));
    }
    return Strings(env, rows);
}

// Sends a report folder with the player's note (blocks: the app's worker thread): [1 if sent,
// what to show]
NATIVE(jobjectArray, reportSend)(JNIEnv* env, jclass, jstring dir, jstring note)
{
    std::string result;
    bool ok = ReportSend_Send(P(Str(env, dir)), Str(env, note), result);
    return Strings(env, { ok ? "1" : "0", result });
}

NATIVE(void, reportDecline)(JNIEnv* env, jclass, jstring dir) { ReportSend_Decline(P(Str(env, dir))); }

// "Report this game": a new report folder for the release installed in dataDir (its log,
// settings and, for an experimental game, its recipe), to send with the player's note, as a
// row like reportsPending's; "" if it couldn't be made.
// The app's own process never runs main() (games run in the ":game" process), so it has to
// tell the crash reports where the user folder is: without it every "Report this game" came
// back empty ("The report couldn't be put together"). And the row is read here rather than
// looked up in reportsPending, which leaves out "report" folders (those are made on request
// and offered right away, never later), so the dialog never showed even when it was made.
NATIVE(jstring, reportMakeGame)(JNIEnv* env, jclass, jstring releaseId, jstring dataDir)
{
    CrashReport_SetUserDir(Platform_UserDir());
    const GameRelease* r = Release_Find(Str(env, releaseId));
    fs::path dir = r ? ReportSend_MakeGameReport(*r, Str(env, dataDir)) : fs::path();
    if (dir.empty()) return Android_NewString(env, "");
    PendingReport p = ReportSend_Read(dir);
    std::string files;
    for (const std::string& f : p.files) files += (files.empty() ? "" : "|") + f;
    auto clean = [](std::string s) { for (char& c : s) if (c == '\t' || c == '\n') c = ' '; return s; };
    std::string row = std::format("{}\t{}\t{}\t{}\t{}\t{}", U8(p.dir), p.kind, clean(p.what), clean(p.game), clean(p.when), files);
    return Android_NewString(env, row.c_str());
}

// ---- the game list's pictures and the player's game folders (MainActivity)

// The picture for an installed game's card: "png:<path>" (the icon its code build made), or
// "rgba:<path>" (the disc's banner: ui/game_art.h, 8 bytes of width and height, then RGBA
// rows), or "" when there is none
NATIVE(jstring, gameArt)(JNIEnv* env, jclass, jstring releaseId, jstring dataDir)
{
    std::string id = Str(env, releaseId), out;
    const GameRelease* r = Release_Find(id);
    std::error_code ec;
    if (r && r->gameInfo)
    {
        fs::path png = GameDll_PathFor(*r->gameInfo, "").replace_extension(".png");
        if (fs::exists(png, ec)) out = "png:" + U8(png);
    }
    if (out.empty() && GameArt_FromInstall(id, P(Str(env, dataDir))))
    {
        std::string url = GameArt_Url(id);
        if (url.rfind("file:", 0) == 0) out = "rgba:" + url.substr(5);
    }
    return Android_NewString(env, out.c_str());
}

// A game file in one of the player's game folders (a path the app can open: /proc/self/fd/<n>; name:
// what Android calls it): "<game ID>\t<title>\t<1 if the hub knows the game (a recipe), 0:
// experimental>\t<its picture, as gameArt>\t<the console whose key file is needed to read it, or \"\">", or "" when it
// isn't a game we know (a file that needs a key can have no ID)
NATIVE(jstring, discInfo)(JNIEnv* env, jclass, jstring imagePath, jstring name)
{
    fs::path image = P(Str(env, imagePath));
    GameFile_Named named(image, Android_Utf8(env, name));
    std::string id = Install_GameId(image);
    std::string headerTitle, needsKey;
    if (id.empty()) needsKey = Install_NeedsKey(image, id, headerTitle);
    else headerTitle = Install_GameTitle(image);
    if (id.empty() && needsKey.empty()) return Android_NewString(env, "");
    const GameRelease* r = Release_Find(id);
    std::string title = r && r->gameInfo ? r->gameInfo->title : headerTitle;
    for (char& c : title)
        if (c == '\t' || c == '\n') c = ' ';
    std::string art;
    if (needsKey.empty() && GameArt_FromImage(id, image))
    {
        std::string url = GameArt_Url(id);
        if (url.rfind("file:", 0) == 0) art = "rgba:" + url.substr(5);
    }
    return Android_NewString(env, std::format("{}\t{}\t{}\t{}\t{}", id, title, r ? 1 : 0, art, needsKey).c_str());
}

// What the list says about a game file that isn't installed, by its ID (discInfo; not kept with it: a
// new version of the app can know the game): StatusColumns, then "\t<what we saw in our tests, or \"\">"
// and "\t<1 if it can't be installed: an Xbox disc no recipe knows>"
NATIVE(jstring, fileStatus)(JNIEnv* env, jclass, jstring gameId)
{
    const std::string id = Str(env, gameId);
    const GameRelease* r = Release_Find(id);
    const GameInfo* game = r ? r->gameInfo : nullptr;
    const GameStatus s = GameStatus_NotInstalled(game, id);
    return Android_NewString(env, std::format("{}\t{}\t{}", StatusColumns(game, id, s), s.tested ? TestedGames_Text(*s.tested) : std::string(),
                                              s.unplayable ? 1 : 0).c_str());
}

// Which on-screen controls fit the game, for player 1 as its settings make them: "gc" (a
// GameCube controller: a GameCube game, or a Wii game played with one), "wii" (a Wii Remote and
// Nunchuk), "wii-sword" (the same, in a game with sword motions: Swing and Shake buttons),
// "wii-sideways" (a Wii Remote held sideways, motion profile "sideways"), as input/pad_hle.cpp's
// Gamepad_Type and input/motion.cpp decide
NATIVE(jstring, touchLayout)(JNIEnv* env, jclass, jstring releaseId)
{
    const GameInfo* game = GameOf(Str(env, releaseId));
    std::string out = "gc";
    if (game && Game_Is(game, "wii"))
    {
        GameFolder_UseSettings(*game);
        // (as Gamepad_Type for a Wii game: player 1's Wii Remote first, then the GameCube port)
        int t = g_config.controllerType[0], w = g_config.wiimoteType[0];
        bool gc = w != 2 && w != 3 && (t == 1 || t == 5 || (t == 0 && game->gameCubeController));
        std::string profile = game->motionProfile ? game->motionProfile : "";
        if (!gc) out = profile == "sideways" ? "wii-sideways" : profile == "sword" ? "wii-sword" : "wii";
    }
    return Android_NewString(env, out.c_str());
}

// ---- RetroAchievements (achievements/achievements.h): the Settings screen's account

// [enabled ("true"/"false"), the user name, "true" if logged in]
NATIVE(jobjectArray, raAccount)(JNIEnv* env, jclass)
{
    RaAccount a = Achievements_Account();
    jobjectArray r = env->NewObjectArray(3, env->FindClass("java/lang/String"), nullptr);
    const std::string v[3] = { a.enabled ? "true" : "false", a.user, a.token.empty() ? "false" : "true" };
    for (int i = 0; i < 3; i++)
    {
        jstring s = Android_NewString(env, v[i].c_str());
        env->SetObjectArrayElement(r, i, s);
        env->DeleteLocalRef(s);
    }
    return r;
}

NATIVE(void, raSetEnabled)(JNIEnv*, jclass, jboolean on) { Achievements_SetEnabled(on); }
NATIVE(void, raLogout)(JNIEnv*, jclass) { Achievements_Logout(); }

// Logs in (blocking: call it off the UI thread); "" when it worked, else why not
NATIVE(jstring, raLogin)(JNIEnv* env, jclass, jstring user, jstring password)
{
    std::string error;
    bool ok = Achievements_Login(Str(env, user), Str(env, password), error);
    return Android_NewString(env, ok ? "" : error.c_str());
}
