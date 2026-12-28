// SPDX-License-Identifier: GPL-3.0-or-later
// "Build all" (build_queue.h).
#include "build_queue.h"
#include "build_notes.h"
#include "game_build.h"
#include "game_dll.h"
#include "rom_build.h"
#include "../external.h"
#include "../game_folder.h"
#include "../install/install.h"
#include "../install/local_games.h"
#include "../install/releases.h"
#include "../install/rom_games.h"
#include "../hw/dsp.h"
#include "../log.h"
#include "../mods/code_mods.h"
#include "../platform/library_check.h"
#include "../platform/platform.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <format>
#include <fstream>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;

namespace
{
std::mutex s_lock;
BuildQueueState s_state;
bool s_cancelling = false;   // Cancel: the build under way ends as cancelled, not failed

// The install under way (a game in a game folder that wasn't installed): on a thread of its
// own (it takes a minute or more); BuildQueue_Poll takes its end on the polling thread, which
// owns the game list (LocalGames_Rescan) the new game is found in
std::thread s_installThread;
std::atomic<bool> s_installEnded{ false };
InstallProgress s_installProgress;
InstallResult s_installResult = InstallResult::Ok;
std::string s_installError;
fs::path s_installedTo;


// Whether the library file holds this text (its stamp is a string in it: build_game_dll.py
// compiles "gen:<hash> lib:<hash>" into it), read in blocks without loading the library
bool FileHas(const fs::path& file, const std::string& text)
{
    std::ifstream f(file, std::ios::binary);
    if (!f || text.empty()) return false;
    std::vector<char> buf(1 << 20);
    std::string carry;
    while (f)
    {
        f.read(buf.data(), (std::streamsize)buf.size());
        std::streamsize n = f.gcount();
        if (n <= 0) break;
        std::string block = carry + std::string(buf.data(), (size_t)n);
        if (block.find(text) != std::string::npos) return true;
        carry = block.size() >= text.size() ? block.substr(block.size() - text.size() + 1) : block;
    }
    return false;
}

// Makes this game the current one with its own settings, and back (the hub's chosen game: its
// settings window keeps showing its own)
struct UseGame
{
    const GameInfo* prev = Game_Current();
    explicit UseGame(const GameInfo& game)
    {
        Game_SetCurrent(&game);
        GameFolder_UseSettings(game);
    }
    ~UseGame()
    {
        Game_SetCurrent(prev);
        if (prev) GameFolder_UseSettings(*prev);
    }
};

// Starts the next waiting game (with the code mods on in its own settings); false when none
// is left. Caller holds the lock.
bool StartNext()
{
    for (int i = 0; i < (int)s_state.items.size(); i++)
    {
        BuildQueueItem& it = s_state.items[i];
        if (it.state != BuildQueueItem::State::Waiting) continue;
        if (!it.image.empty())
        {
            // not installed yet: installed first (the build follows when it ends: Poll)
            it.state = BuildQueueItem::State::Installing;
            s_state.current = i;
            s_installEnded = false;
            s_installProgress.done = 0;
            s_installProgress.total = 0;
            s_installProgress.cancel = false;
            s_installProgress.note.clear();
            s_installError.clear();
            // its folder is chosen now, not when the list was made: a game of the same title that was
            // installed since then may have taken the one that was free (they would share their saves)
            if (GameFolder_PerGame() && !it.releaseId.empty())
                it.installTo = GameFolder_InstallDir(it.releaseId, it.installTo.parent_path(), it.title);
            s_installedTo = it.installTo;
            LOG_INFO("build all: installing {} from {} ({} of {})", it.title, it.image.string(), i + 1, s_state.items.size());
            if (s_installThread.joinable()) s_installThread.join();
            s_installThread = std::thread([image = it.image, to = it.installTo] {
                // (any GameCube or Wii disc, as the hub installs it: one without a recipe here
                // becomes an experimental game; another revision goes to a folder of its own)
                s_installResult = Install_Run(image, to, s_installProgress, s_installError, GameFolder_PerGame(), &s_installedTo);
                s_installEnded = true;
            });
            return true;
        }
        // (by its release: a pointer from before an install's LocalGames_Rescan may be gone)
        if (const GameRelease* r = Release_Find(it.releaseId); r && r->gameInfo) it.game = r->gameInfo;
        if (!it.game)
        {
            it.state = BuildQueueItem::State::Failed;
            it.message = "its game wasn't found";
            s_state.failed++;
            continue;
        }
        std::string error;
        bool started;
        {
            UseGame use(*it.game);
            started = GameBuild_Start(*it.game, error, CodeMods_EnabledDirs(it.releaseId), it.mode);
        }
        if (started)
        {
            it.state = BuildQueueItem::State::Building;
            s_state.current = i;
            LOG_INFO("build all: {} ({} of {})", it.title, i + 1, s_state.items.size());
            return true;
        }
        it.state = BuildQueueItem::State::Failed;
        it.message = error;
        s_state.failed++;
        LOG_WARN("build all: {} didn't start: {}", it.title, error);
    }
    return false;
}
// Whether a sound program saved in this folder (dsp_ucode/*.bin) after the library was built has
// no native mixer: the next build recompiles it (one a native mixer plays needs no build)
bool NewerSoundProgram(const fs::path& dir, fs::file_time_type built)
{
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec) && it->path().extension() == ".bin" && it->last_write_time(ec) > built &&
            !DSP_HasNativeMixer(it->path().string()))
            return true;
    return false;
}

// Why a built game needs building again for the settings it plays with ("" when it doesn't):
// - code it loaded while playing that isn't built in (module_dump/<ID>/pending.txt, cpu.cpp
//   SaveModuleDump; the launcher offers that build for the picked game too)
// - Fully native on (set for it or globally): a library not built fully native
//   (<library>.native, tools/build_game_code.py mark_native), or code the game ran that the
//   library left out (recomp_discovered.txt changed after it was built: in the fully native
//   mode that code stops the game until a build takes it in)
// - a sound program the game uploaded, saved after the library was built (dsp_ucode/,
//   audio/dsp_ucode_store.h), that no native mixer plays: the next build recompiles it into the
//   library; until then the DSP interprets it
// ("after it was built": or after a build last found its code unchanged, BuildNotes_LibraryTime.
// Before, a sound program or a list that changed nothing in the code was asked for again each time)
std::string BuildNeededForSettings(const GameInfo& game, const std::string& releaseId, const fs::path& data,
                                   const fs::path& lib)
{
    std::error_code ec;
    if (fs::exists(Platform_UserDir() / "module_dump" / releaseId / "pending.txt", ec))
        return "Loaded code while playing that isn't built in yet";
    Config c = GameFolder_SettingsOf(game);
    fs::file_time_type built = BuildNotes_LibraryTime(lib, ec);
    if (ec) return {};
    if (c.fullyNative)
    {
        if (!fs::exists(fs::path(lib.string() + ".native"), ec)) return "Fully native is on: not built fully native yet";
        fs::file_time_type ran = fs::last_write_time(data / "recomp_discovered.txt", ec);
        if (!ec && ran > built) return "Fully native is on: ran code that isn't built in yet";
    }
    if (NewerSoundProgram(data / "dsp_ucode", built))
        return "Has sound code that isn't built in yet";
    return {};
}

// Why a library that is there can't be used, seen from its headers ("" when nothing is wrong)
std::string DamagedReason(const fs::path& lib)
{
    const std::string problem = LibraryFile_Problem(lib);
    if (problem.empty()) return {};
    LOG_INFO("build all: {}: {}", lib.string(), problem);
    return "Its library is damaged";
}
}   // namespace

std::vector<BuildQueueItem> BuildQueue_Find(const std::vector<fs::path>& installs)
{
    std::vector<BuildQueueItem> out;
    for (const fs::path& data : installs)
    {
        std::string id = Release_InstalledId(data);
        const GameRelease* r = Release_Find(id);
        if (!r || !r->gameInfo) continue;
        const GameInfo& game = *r->gameInfo;
        if (Game_IsExternal(&game))
        {
            // an Xbox / Xbox 360 game: its console family's library, from the build kit
            // (tools/build_xbox_code.py; batch 10), when it isn't there or another kit made it
            // (external.h External_Outdated). Not with the developer option (its own program).
            if (External_DevProgram(game)) continue;
            // (Android: only where this app's kit builds that console's games: an Xbox 360 game
            // with the Xbox 360 build kit in the APK, external.h External_KitBuilds)
            if (!External_KitBuilds(game)) continue;
            bool seen = false;
            for (auto& o : out) seen |= o.game == &game;
            if (seen) continue;
            BuildQueueItem item;
            item.game = &game;
            item.releaseId = id;
            item.title = game.title;
            item.data = data;
            if (!External_Built(game)) item.reason = "Not built yet";
            // (damaged: a whole build, the mode it starts with, not one "if changed")
            else if (std::string damaged = DamagedReason(External_BuiltPath(game)); !damaged.empty()) item.reason = damaged;
            else if (External_Outdated(game))
            {
                // built here with another kit: first looked at for whether the update changes this
                // game at all, as a GameCube/Wii one (tools/xbox_code_inputs.py)
                const bool imported = External_Imported(game);
                item.reason = imported ? "Not built by this program (imported)" : "Built by an older version";
                if (!imported) item.mode = GameBuildMode::IfChanged;
            }
            else continue;
            out.push_back(item);
            continue;
        }
        if (RomConsole_Of(&game))
        {
            // a small console's game (rom_build.h): everything it needs to know is quickly read here
            BuildQueueItem item;
            item.game = &game;
            item.releaseId = id;
            item.title = game.title;
            item.data = data;
            item.reason = RomBuild_Reason(game);
            if (!item.reason.empty()) out.push_back(item);
            continue;
        }
        // the same game installed twice (two releases share one library): once
        bool seen = false;
        for (auto& o : out) seen |= o.game == &game;
        if (seen) continue;
        std::vector<fs::path> mods;
        {
            UseGame use(game);
            mods = CodeMods_EnabledDirs(id);
        }
        fs::path lib = GameDll_Path(game, mods), plain = GameDll_Path(game);
        std::error_code ec;
        BuildQueueItem item;
        item.game = &game;
        item.releaseId = id;
        item.title = game.title;
        item.data = data;
        if (!fs::exists(plain, ec) && !fs::exists(lib, ec)) item.reason = "Not built yet";
        else if (!mods.empty() && !fs::exists(lib, ec)) item.reason = "Not built with its code mods";
        // damaged: a whole build, before anything below that asks for one only "if changed". Its code
        // may well be the same, and a library cut short can still hold its stamp
        else if (std::string damaged = DamagedReason(fs::exists(lib, ec) ? lib : plain); !damaged.empty()) item.reason = damaged;
        // an experimental game whose recipe an older SDK search made (game_build.h): its
        // build makes the recipe again first (and then sees whether the code changed)
        else if (GameBuild_RecipeOutdated(game))
        {
            item.reason = "Built by an older version";
            item.mode = GameBuildMode::IfChanged;
        }
        // what playing it left for its next build, which the settings it plays with want in
        // its code (BuildNeededForSettings): built again, only what changed is compiled
        else if (std::string why = BuildNeededForSettings(game, id, data, fs::exists(lib, ec) ? lib : plain); !why.empty())
        {
            item.reason = why;
            item.mode = GameBuildMode::IfChanged;
        }
        else if (std::vector<std::string> want = GameDll_ExpectedStamp(game); !want.empty())
        {
            // (an experimental game: the scripts' and the library's part of its stamp, '\n'
            // between them; FileHas looks for each)
            item.stampFile = fs::exists(lib, ec) ? lib : plain;
            for (const std::string& part : want) item.stamp += (item.stamp.empty() ? "" : "\n") + part;
            // (built, by an older version: its code may well be the same with this one's)
            item.mode = GameBuildMode::IfChanged;
        }
        else continue;
        out.push_back(item);
    }
    return out;
}

void BuildQueue_CheckStamps(std::vector<BuildQueueItem>& items)
{
    std::erase_if(items, [](BuildQueueItem& it) {
        if (it.stampFile.empty()) return false;
        // a library this PC refuses to load (an "fma3" library on a processor without FMA3: one
        // built on another PC, or a work folder moved to an older PC) needs building again,
        // plain here, whatever its stamp says: its gen: and lib: parts can match this program
        // exactly, which alone would count it as up to date. Before, "Build all" then said there
        // was nothing to build while the game's own page said "Rebuild needed" (C1f review F3).
        // A whole build, not IfChanged: its code is the same, only the variant changes.
        if (GameDll_RefusedHere(it.stampFile))
        {
            it.reason = "Built for a processor with FMA3, which this PC's processor lacks";
            it.mode = GameBuildMode::Build;
            LOG_INFO("build all: {}: {} (the load check refuses {})", it.title, it.reason, it.stampFile.string());
            return false;
        }
        // (built from this program's scripts: every part of the stamp is in the file)
        bool all = true;
        size_t from = 0;
        while (all && from <= it.stamp.size())
        {
            size_t nl = it.stamp.find('\n', from);
            if (nl == std::string::npos) nl = it.stamp.size();
            all = FileHas(it.stampFile, it.stamp.substr(from, nl - from));
            from = nl + 1;
        }
        if (all) return true;
        // its code was checked and found the same with this program's scripts: the note next
        // to the library says it stands for them (game_dll.h GameDll_StandsFor)
        std::string built = GameDll_VerifiedFor(it.stampFile);
        if (!built.empty() && FileHas(it.stampFile, built))
        {
            std::vector<std::string> want;
            size_t from = 0;
            while (from <= it.stamp.size())
            {
                size_t nl = it.stamp.find('\n', from);
                if (nl == std::string::npos) nl = it.stamp.size();
                want.push_back(it.stamp.substr(from, nl - from));
                from = nl + 1;
            }
            if (GameDll_StandsFor(it.stampFile, built, want)) return true;
        }
        it.reason = "Built by an older version";
        return false;
    });
}

BuildQueueItem BuildQueue_NotInstalled(const fs::path& image, const std::string& releaseId, const std::string& title,
                                       const fs::path& installTo)
{
    BuildQueueItem item;
    item.releaseId = releaseId;
    item.title = title;
    item.image = image;
    item.installTo = installTo;
    item.reason = "Not installed: installed from its disc image first";
    return item;
}

bool BuildQueue_Start(std::vector<BuildQueueItem> items, std::string& error)
{
    std::lock_guard lk(s_lock);
    if (s_state.active || GameBuild_Peek().running)
    {
        error = "a build is already running";
        return false;
    }
    s_state = BuildQueueState{};
    s_cancelling = false;
    s_state.items = std::move(items);
    s_state.active = true;
    LOG_INFO("build all: {} games", s_state.items.size());
    if (!StartNext()) s_state.active = false, s_state.finished = true;
    return true;
}

BuildQueueState BuildQueue_Poll(GameBuildState* build)
{
    GameBuildState b = GameBuild_Poll();
    if (build) *build = b;
    std::lock_guard lk(s_lock);
    // an install that ended: its game is found (an experimental one from its install) and
    // built next; a failed or cancelled one is passed over
    if (s_state.active && s_state.current >= 0 && s_state.items[s_state.current].state == BuildQueueItem::State::Installing)
    {
        BuildQueueItem& it = s_state.items[s_state.current];
        s_state.installDone = s_installProgress.done;
        s_state.installTotal = s_installProgress.total;
        if (s_installEnded)
        {
            if (s_installThread.joinable()) s_installThread.join();
            const GameRelease* r = nullptr;
            if (s_installResult == InstallResult::Ok)
            {
                LocalGames_Rescan();   // (an experimental game is found from its install)
                std::string id = Release_InstalledId(s_installedTo);
                r = Release_Find(id);
                // (an Xbox / Xbox 360 game too: its library is built next, like any game's code)
                if (r && r->gameInfo && !(Game_IsExternal(r->gameInfo) && External_DevProgram(*r->gameInfo)))
                {
                    it.releaseId = id;
                    it.data = s_installedTo;
                }
                else r = nullptr;
            }
            it.image.clear();
            if (r)
            {
                LOG_INFO("build all: {} installed to {}", it.title, s_installedTo.string());
                s_state.installed++;
                it.game = r->gameInfo;
                it.note = s_installProgress.note;
                if (!it.note.empty()) LOG_WARN("build all: {}", it.note);
                it.state = BuildQueueItem::State::Waiting;   // (built next: StartNext below)
                if (!RomBuild_Wanted(*r->gameInfo))
                {
                    it.state = BuildQueueItem::State::Built, it.installedOnly = true;
                    LOG_INFO("build all: {} plays without a build", it.title);
                }
            }
            else if (s_installResult == InstallResult::Canceled)
                it.state = BuildQueueItem::State::Cancelled;
            else
            {
                it.state = BuildQueueItem::State::Failed;
                it.message = "installing it didn't work: " + (s_installError.empty() ? std::string("the installed game wasn't found")
                                                                                       : s_installError);
                s_state.failed++;
                LOG_WARN("build all: {}: {}", it.title, it.message);
            }
            s_state.current = -1;
        }
    }
    if (s_state.active && b.finished && s_state.current >= 0)
    {
        BuildQueueItem& it = s_state.items[s_state.current];
        if (it.state == BuildQueueItem::State::Building)
        {
            it.state = b.ok ? BuildQueueItem::State::Built : s_cancelling ? BuildQueueItem::State::Cancelled
                                                                          : BuildQueueItem::State::Failed;
            it.message = b.message;
            it.unchanged = b.ok && b.unchanged;
            it.changedFiles = b.changedFiles;
            if (b.ok) s_state.built++;
            else if (!s_cancelling) s_state.failed++;
            s_state.unchanged += it.unchanged;
            LOG_INFO("build all: {}: {}", it.title,
                     !b.ok           ? "failed: " + b.message
                     : it.unchanged  ? std::string("its code is the same: nothing built")
                     : it.mode == GameBuildMode::Check ? std::format("{} code files changed", it.changedFiles)
                                                       : std::string("built"));
        }
        s_state.current = -1;
    }
    // the next one, unless paused (or the last one is still building)
    if (s_state.active && s_state.current < 0 && !GameBuild_Peek().running && !s_state.paused && !StartNext())
    {
        s_state.active = false;
        s_state.finished = true;
        LOG_INFO("build all: done, {} built, {} failed", s_state.built, s_state.failed);
    }
    BuildQueueState out = s_state;
    s_state.finished = false;
    return out;
}

void BuildQueue_Clear()
{
    std::lock_guard lk(s_lock);
    if (!s_state.active) s_state = BuildQueueState{};
}

BuildQueueState BuildQueue_Peek()
{
    std::lock_guard lk(s_lock);
    return s_state;
}

bool BuildQueue_Active()
{
    std::lock_guard lk(s_lock);
    return s_state.active;
}

void BuildQueue_Pause(bool paused)
{
    std::lock_guard lk(s_lock);
    s_state.paused = paused;
}

void BuildQueue_Cancel()
{
    std::lock_guard lk(s_lock);
    if (!s_state.active) return;
    for (auto& it : s_state.items)
        if (it.state == BuildQueueItem::State::Waiting) it.state = BuildQueueItem::State::Cancelled;
    s_state.paused = false;
    s_cancelling = true;
    s_installProgress.cancel = true;   // (an install under way stops; Poll takes its end)
    // (waited for: it stops within a moment, and a thread left running when the program ends
    // would end it with an error)
    if (s_installThread.joinable()) s_installThread.join();
    GameBuild_Cancel();   // (the current one ends as failed: its finish is taken by the next poll)
}
