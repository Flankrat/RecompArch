// SPDX-License-Identifier: GPL-2.0-only
// "Build all" (build_queue.h).
#include "build_queue.h"
#include "game_build.h"
#include "game_dll.h"
#include "../game_folder.h"
#include "../install/releases.h"
#include "../log.h"
#include "../mods/code_mods.h"

#include <cstring>
#include <fstream>
#include <mutex>

namespace fs = std::filesystem;

struct CodeStamp { const char* game; const char* stamp; };
extern const CodeStamp g_codeStamps[];   // (generated: code_stamps.cpp, tools/code_stamp.py --cpp)

namespace
{
std::mutex s_lock;
BuildQueueState s_state;
bool s_cancelling = false;   // Cancel: the build under way ends as cancelled, not failed

// The stamp this program expects in the game's library, or null when it has none for it
const char* ExpectedStamp(const GameInfo& game)
{
    for (const CodeStamp* s = g_codeStamps; s->game; s++)
        if (!std::strcmp(s->game, game.id)) return s->stamp;
    return nullptr;
}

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
        std::string error;
        bool started;
        {
            UseGame use(*it.game);
            started = GameBuild_Start(*it.game, error, CodeMods_EnabledDirs(it.releaseId));
        }
        if (started)
        {
            it.state = BuildQueueItem::State::Building;
            s_state.current = i;
            LOG_INFO("build all: {} ({} of {})", it.game->title, i + 1, s_state.items.size());
            return true;
        }
        it.state = BuildQueueItem::State::Failed;
        it.message = error;
        s_state.failed++;
        LOG_WARN("build all: {} didn't start: {}", it.game->title, error);
    }
    return false;
}
}   // namespace

std::vector<BuildQueueItem> BuildQueue_Find(const std::vector<fs::path>& installs)
{
    std::vector<BuildQueueItem> out;
    for (const fs::path& data : installs)
    {
        std::string id = Release_InstalledId(data);
        const GameRelease* r = Release_Find(id);
        if (!r || !r->gameInfo || Game_IsExternal(r->gameInfo)) continue;   // (another core's program: not built here)
        const GameInfo& game = *r->gameInfo;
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
        item.data = data;
        if (!fs::exists(plain, ec) && !fs::exists(lib, ec)) item.reason = "Not built yet";
        else if (!mods.empty() && !fs::exists(lib, ec)) item.reason = "Not built with its code mods";
        else if (const char* stamp = ExpectedStamp(game))
        {
            item.stampFile = fs::exists(lib, ec) ? lib : plain;
            item.stamp = stamp;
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
        if (FileHas(it.stampFile, it.stamp)) return true;   // (built from this program's scripts)
        it.reason = "Built by an older version";
        return false;
    });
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
    if (s_state.active && b.finished && s_state.current >= 0)
    {
        BuildQueueItem& it = s_state.items[s_state.current];
        if (it.state == BuildQueueItem::State::Building)
        {
            it.state = b.ok ? BuildQueueItem::State::Built : s_cancelling ? BuildQueueItem::State::Cancelled
                                                                          : BuildQueueItem::State::Failed;
            it.message = b.message;
            if (b.ok) s_state.built++;
            else if (!s_cancelling) s_state.failed++;
            LOG_INFO("build all: {}: {}", it.game->title, b.ok ? "built" : "failed: " + b.message);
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
    GameBuild_Cancel();   // (the current one ends as failed: its finish is taken by the next poll)
}
