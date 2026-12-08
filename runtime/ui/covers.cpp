// SPDX-License-Identifier: GPL-2.0-only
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

// GameTDB's cover folders by language/region, as Dolphin picks them from the disc ID's region
// letter (the 4th): the release's own first, then English and US (most scans are there)
std::vector<std::string> Regions(const std::string& id)
{
    std::vector<std::string> out;
    char r = id.size() > 3 ? id[3] : 'E';
    switch (r)
    {
    case 'E': out = { "US" }; break;
    case 'J': out = { "JA" }; break;
    case 'K': out = { "KO" }; break;
    case 'W': out = { "ZH" }; break;
    case 'D': out = { "DE" }; break;
    case 'F': out = { "FR" }; break;
    case 'S': out = { "ES" }; break;
    case 'I': out = { "IT" }; break;
    case 'H': out = { "NL" }; break;
    default: break;   // P, X, Y, Z, U: PAL, English first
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
