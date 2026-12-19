// SPDX-License-Identifier: GPL-3.0-or-later
// Box art for the hub's game list (covers.h).
#include "covers.h"
#include "../config.h"
#include "../log.h"
#include "../net/http.h"
#include "../platform/platform.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace
{
enum class State { Unknown, Asked, Have, None };

std::mutex s_mutex;
std::condition_variable s_cv;
std::map<std::string, State> s_state;   // by game ID
std::deque<std::string> s_queue;        // game IDs to download
bool s_worker = false;

fs::path Dir() { return Platform_UserDir() / "covers"; }

std::string Utf8(const fs::path& p)
{
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// GameTDB's cover folder, as Dolphin's SConfig::GetGameTDBImageRegionCode picks it from the
// disc's region (here from its country letter, the ID's 4th, as Dolphin's
// CountryCodeToRegion does): NTSC-J "JA" ("ZH" for a Taiwanese disc, 'W'), NTSC-U "US",
// NTSC-K "KO", and PAL by the language setting (Options > Configuration: German "DE", French
// "FR", Spanish "ES", Italian "IT", Dutch "NL", anything else "EN"). Then, unlike Dolphin,
// English and US too, where most scans are, rather than no cover at all.
std::vector<std::string> Regions(const std::string& id)
{
    std::vector<std::string> out;
    char r = id.size() > 3 ? id[3] : 'E';
    bool wii = !id.empty() && (id[0] == 'R' || id[0] == 'S');
    switch (r)
    {
    case 'J': out = { "JA" }; break;
    case 'W': out = { "ZH" }; break;
    case 'E': case 'N': case 'B': out = { "US" }; break;
    // (no NTSC-K on GameCube: Dolphin counts these GameCube discs as NTSC-J)
    case 'K': case 'Q': case 'T': out = { wii ? "KO" : "JA" }; break;
    case 'D': case 'F': case 'H': case 'I': case 'L': case 'M': case 'P': case 'R': case 'S': case 'U': case 'V':
    case 'X': case 'Y': case 'Z':
    {
        // PAL: the language the game is set to (config.h language, Wii IPL.LNG numbering)
        static const char* const kPal[] = { "EN", "EN", "DE", "FR", "ES", "IT", "NL" };
        int lang = g_config.language;
        out = { lang >= 0 && lang < 7 ? kPal[lang] : "EN" };
        break;
    }
    default: break;   // an unknown region: "EN", as Dolphin's
    }
    for (const char* f : { "EN", "US" })
        if (std::find(out.begin(), out.end(), f) == out.end()) out.push_back(f);
    return out;
}

void Worker()
{
    for (;;)
    {
        std::string id;
        {
            std::unique_lock lk(s_mutex);
            s_cv.wait(lk, [] { return !s_queue.empty(); });
            id = s_queue.front();
            s_queue.pop_front();
        }
        std::error_code ec;
        fs::create_directories(Dir(), ec);
        bool got = false;
        for (const std::string& region : Regions(id))
        {
            std::string body, error;
            std::string url = "https://art.gametdb.com/wii/cover/" + region + "/" + id + ".png";
            // (a PNG starts with its signature; an error page doesn't)
            if (Http_Get(url, body, error) && body.size() > 8 && body.compare(0, 4, "\x89PNG") == 0)
            {
                fs::path tmp = Dir() / (id + ".png.part");
                std::ofstream(tmp, std::ios::binary).write(body.data(), (std::streamsize)body.size());
                fs::rename(tmp, Dir() / (id + ".png"), ec);
                got = !ec;
                if (got) LOG_INFO("covers: {} from GameTDB ({})", id, region);
                break;
            }
        }
        if (!got)
        {
            // none there (or no connection): not asked again for two weeks
            std::ofstream(Dir() / (id + ".none")) << "no cover found on art.gametdb.com\n";
        }
        std::lock_guard lk(s_mutex);
        s_state[id] = got ? State::Have : State::None;
    }
}
}   // namespace

std::string Covers_Url(const std::string& gameId)
{
    if (gameId.size() != 6) return {};
    std::lock_guard lk(s_mutex);
    State& st = s_state[gameId];
    if (st == State::Unknown)
    {
        // what this PC already has: the cover, or a note that GameTDB had none lately
        std::error_code ec;
        fs::path png = Dir() / (gameId + ".png"), none = Dir() / (gameId + ".none");
        if (fs::exists(png, ec)) st = State::Have;
        else if (fs::exists(none, ec) &&
                 fs::file_time_type::clock::now() - fs::last_write_time(none, ec) < std::chrono::hours(24 * 14))
            st = State::None;
        else if (g_config.gameCovers)
        {
            st = State::Asked;
            s_queue.push_back(gameId);
            if (!s_worker)
            {
                s_worker = true;
                std::thread(Worker).detach();
            }
            s_cv.notify_one();
        }
        else
            return {};   // (off: asked again once it is on)
    }
    if (st != State::Have || !g_config.gameCovers) return {};
    return "file:" + Utf8(Dir() / (gameId + ".png"));
}
