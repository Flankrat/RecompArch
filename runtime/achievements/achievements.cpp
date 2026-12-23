// SPDX-License-Identifier: GPL-3.0-or-later
// RetroAchievements (achievements.h).
#include "achievements.h"
#include "../cpu/ppc_context.h"
#include "../gecko/gecko.h"
#include "../install/install.h"
#include "../kernel/memory.h"
#include "../log.h"
#include "../mods/mods.h"
#include "../notices.h"
#include "../platform/http.h"
#include "../platform/platform.h"
#include "../version.h"

#include <rc_api_user.h>
#include <rc_client.h>
#include <rc_consoles.h>
#include <rc_hash.h>

#include <atomic>
#include <cstring>
#include <format>
#include <fstream>
#include <mutex>
#include <thread>

extern "C" const char* rc_version_string(void);   // (rc_version.h is rcheevos' own)
bool Tas_Active();                                 // tas/tas.h (not included: its probes clash with ppc_context.h's)

namespace fs = std::filesystem;

// ---------------------------------------------------------------- the account
namespace
{
std::mutex s_accountLock;

fs::path AccountFile() { return Platform_UserDir() / "retroachievements.ini"; }

void SaveAccount(const RaAccount& a)
{
    std::ofstream f(AccountFile(), std::ios::binary | std::ios::trunc);
    f << "; RetroAchievements (runtime/achievements/achievements.h): the account games log in with.\n"
         "; The token stands for the password, which isn't kept; Log out in the hub forgets it.\n";
    f << "enabled = " << (a.enabled ? "true" : "false") << "\n";
    f << "user = " << a.user << "\n";
    f << "token = " << a.token << "\n";
}
}   // namespace

RaAccount Achievements_Account()
{
    std::lock_guard lk(s_accountLock);
    RaAccount a;
    std::ifstream f(AccountFile(), std::ios::binary);
    std::string line;
    while (std::getline(f, line))
    {
        if (line.empty() || line[0] == ';') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        auto trim = [](std::string s) {
            while (!s.empty() && (s.back() == ' ' || s.back() == '\r' || s.back() == '\t')) s.pop_back();
            size_t b = s.find_first_not_of(" \t");
            return b == std::string::npos ? std::string() : s.substr(b);
        };
        std::string key = trim(line.substr(0, eq)), val = trim(line.substr(eq + 1));
        if (key == "enabled") a.enabled = val == "true" || val == "1";
        else if (key == "user") a.user = val;
        else if (key == "token") a.token = val;
    }
    return a;
}

void Achievements_SetEnabled(bool on)
{
    RaAccount a = Achievements_Account();
    std::lock_guard lk(s_accountLock);
    a.enabled = on;
    SaveAccount(a);
}

void Achievements_Logout()
{
    RaAccount a = Achievements_Account();
    std::lock_guard lk(s_accountLock);
    a.token.clear();
    SaveAccount(a);
    LOG_INFO("RetroAchievements: logged out");
}

std::string Achievements_UserAgent()
{
    // RecompArch/<version> (<OS>) rcheevos/<version>: a numeric version, as RA asks (a local
    // build's "v0.1.0-12-gabc1234" is 0.1.0)
    std::string v = g_version;
    if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.erase(0, 1);
    size_t end = v.find_first_not_of("0123456789.");
    if (end != std::string::npos) v.resize(end);
    if (v.empty()) v = "0";
#if defined(_WIN32)
    const char* os = "Windows";
#elif defined(__ANDROID__)
    const char* os = "Android";
#else
    const char* os = "Linux";
#endif
    return std::format("RecompArch/{} ({}) rcheevos/{}", v, os, rc_version_string());
}

namespace
{
// One of rcheevos' server calls through our HTTP (platform/http.h); false: no answer came
bool ServerCall(const rc_api_request_t& req, HttpAnswer& answer, std::string& error)
{
    std::vector<std::string> headers = { "User-Agent: " + Achievements_UserAgent() };
    if (req.post_data && req.content_type) headers.push_back(std::string("Content-Type: ") + req.content_type);
    return Http_Request(req.url, headers, req.post_data ? req.post_data : "", answer, error);
}
}   // namespace

bool Achievements_Login(const std::string& user, const std::string& password, std::string& error)
{
    rc_api_login_request_t params{};
    params.username = user.c_str();
    params.password = password.c_str();
    rc_api_request_t req{};
    if (rc_api_init_login_request(&req, &params) != RC_OK)
    {
        error = "the name or password is empty";
        return false;
    }
    HttpAnswer answer;
    bool reached = ServerCall(req, answer, error);
    rc_api_destroy_request(&req);
    if (!reached) return false;
    rc_api_server_response_t resp{ answer.body.c_str(), answer.body.size(), (int)answer.status };
    rc_api_login_response_t login{};
    int r = rc_api_process_login_server_response(&login, &resp);
    bool ok = r == RC_OK && login.response.succeeded && login.api_token && *login.api_token;
    if (ok)
    {
        RaAccount a = Achievements_Account();
        std::lock_guard lk(s_accountLock);
        a.enabled = true;
        a.user = login.username ? login.username : user;
        a.token = login.api_token;
        SaveAccount(a);
        LOG_INFO("RetroAchievements: logged in as {}", a.user);
    }
    else
        error = login.response.error_message && *login.response.error_message
                    ? login.response.error_message
                    : std::format("RetroAchievements answered with status {}", answer.status);
    rc_api_destroy_login_response(&login);
    return ok;
}

// ---------------------------------------------------------------- the game
namespace
{
rc_client_t* s_client = nullptr;
std::atomic<bool> s_loaded{ false };       // a game with achievements is loaded: do_frame
std::atomic<uint64_t> s_lastFrame{ 0 };    // Platform_TickMs of the last frame (the idle thread)
std::string s_dataDir;
bool s_wii = false;
std::mutex s_statusLock;
std::string s_status;

void SetStatus(const std::string& s)
{
    std::lock_guard lk(s_statusLock);
    s_status = s;
}

// The game's memory as RA addresses it: GameCube RAM from 0 (MEM1), the Wii's MEM2 from
// 0x10000000 (rcheevos' consoleinfo.c memory regions), big-endian bytes as the console has them
uint32_t ReadMemory(uint32_t address, uint8_t* buffer, uint32_t n, rc_client_t*)
{
    uint32_t end = s_wii && address >= 0x10000000 ? 0x10000000 + MEM2_SIZE : MEM1_SIZE;
    if (address >= end) return 0;
    n = std::min(n, end - address);
    memcpy(buffer, PhysPtr(address), n);
    return n;
}

// rcheevos' server calls, each on a thread of its own (it waits for none of them)
void ServerCallAsync(const rc_api_request_t* request, rc_client_server_callback_t callback, void* data, rc_client_t*)
{
    struct Req
    {
        std::string url, post, type;
    };
    Req r{ request->url, request->post_data ? request->post_data : "", request->content_type ? request->content_type : "" };
    std::thread([r, callback, data] {
        rc_api_request_t req{};
        req.url = r.url.c_str();
        req.post_data = r.post.empty() ? nullptr : r.post.c_str();
        req.content_type = r.type.empty() ? nullptr : r.type.c_str();
        HttpAnswer answer;
        std::string error;
        rc_api_server_response_t resp{};
        if (ServerCall(req, answer, error))
        {
            resp.body = answer.body.c_str();
            resp.body_length = answer.body.size();
            resp.http_status_code = (int)answer.status;
        }
        else
        {
            // (no answer: rcheevos tries an unlock again later)
            LOG_WARN("RetroAchievements: {}", error);
            resp.body = error.c_str();
            resp.body_length = error.size();
            resp.http_status_code = RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR;
        }
        callback(&resp, data);
    }).detach();
}

void OnLog(const char* message, const rc_client_t*) { LOG_INFO("RetroAchievements: {}", message); }

// The badge of an achievement (unlocked look) and the game's icon, as RetroAchievements'
// image addresses: the notices show them beside the text (Notice_PostImage downloads them)
std::string BadgeUrl(const rc_client_achievement_t* a)
{
    char url[512] = {};
    return rc_client_achievement_get_image_url(a, RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED, url, sizeof(url)) == RC_OK ? url : "";
}
std::string GameIconUrl(const rc_client_game_t* g)
{
    char url[512] = {};
    return g && rc_client_game_get_image_url(g, url, sizeof(url)) == RC_OK ? url : "";
}

void OnEvent(const rc_client_event_t* e, rc_client_t* client)
{
    switch (e->type)
    {
    case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED:
        if (const rc_client_achievement_t* a = e->achievement)
        {
            Notice_PostImage(NoticeKind::Achievement, std::format("Achievement unlocked: {} ({} points)", a->title, a->points),
                             a->description ? a->description : "", BadgeUrl(a));
            rc_client_user_game_summary_t sum{};
            rc_client_get_user_game_summary(client, &sum);
            const rc_client_game_t* g = rc_client_get_game_info(client);
            SetStatus(std::format("{}: {} of {} unlocked", g && g->title ? g->title : "", sum.num_unlocked_achievements,
                                  sum.num_core_achievements));
        }
        break;
    case RC_CLIENT_EVENT_GAME_COMPLETED:
    {
        const rc_client_game_t* g = rc_client_get_game_info(client);
        Notice_PostImage(NoticeKind::Achievement, "Game completed",
                         std::format("Every achievement of {} is unlocked.", g && g->title ? g->title : "the game"), GameIconUrl(g));
        break;
    }
    case RC_CLIENT_EVENT_SERVER_ERROR:
        if (e->server_error)
            Notice_Post(NoticeKind::Warning, "RetroAchievements", std::format("The server answered {}: {}",
                        e->server_error->api ? e->server_error->api : "", e->server_error->error_message ? e->server_error->error_message : ""));
        break;
    case RC_CLIENT_EVENT_DISCONNECTED:
        Notice_Post(NoticeKind::Warning, "RetroAchievements", "Unlocks can't reach the server; they're sent once it can be reached again.");
        break;
    case RC_CLIENT_EVENT_RECONNECTED:
        Notice_Post(NoticeKind::Info, "RetroAchievements", "Connected again: every unlock was sent.");
        break;
    default:
        break;   // (leaderboards and indicators: hardcore's, or not shown yet)
    }
}

// RA's hash of the disc: kept by the install (disc/ra_hash.txt); else a GameCube disc's from
// the installed files (the hash reads only the headers and main.dol), a Wii disc's from its
// image if it is still where it was installed from
struct SysDisc
{
    std::vector<uint8_t> head;   // boot.bin, bi2.bin and the apploader, as at the disc's start
    std::vector<uint8_t> dol;
    uint64_t dolAt = 0;
    uint64_t pos = 0;
};
thread_local SysDisc* t_sysDisc = nullptr;

bool ReadFile(const fs::path& p, std::vector<uint8_t>& out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool HashGameCubeFromFiles(const fs::path& dataDir, std::string& hash)
{
    SysDisc d;
    std::vector<uint8_t> boot, bi2, apploader;
    fs::path sys = dataDir / "sys";
    if (!ReadFile(sys / "boot.bin", boot) || boot.size() < 0x440 || !ReadFile(sys / "bi2.bin", bi2) ||
        !ReadFile(sys / "apploader.img", apploader) || !ReadFile(sys / "main.dol", d.dol))
        return false;
    boot.resize(0x440);
    bi2.resize(0x2000);
    d.head = boot;
    d.head.insert(d.head.end(), bi2.begin(), bi2.end());
    d.head.insert(d.head.end(), apploader.begin(), apploader.end());
    d.dolAt = ((uint64_t)boot[0x420] << 24) | ((uint64_t)boot[0x421] << 16) | ((uint64_t)boot[0x422] << 8) | boot[0x423];
    rc_hash_iterator_t it;
    memset(&it, 0, sizeof(it));
    it.path = "disc";
    it.callbacks.filereader.open = [](const char*) -> void* { return t_sysDisc; };
    it.callbacks.filereader.seek = [](void* h, int64_t off, int origin) {
        auto* s = (SysDisc*)h;
        s->pos = origin == SEEK_SET ? (uint64_t)off : origin == SEEK_CUR ? s->pos + off : s->pos;
    };
    it.callbacks.filereader.tell = [](void* h) -> int64_t { return (int64_t)((SysDisc*)h)->pos; };
    it.callbacks.filereader.read = [](void* h, void* buf, size_t n) -> size_t {
        // (the disc as far as the hash reads it: its start, and main.dol where boot.bin puts it;
        // anything else reads as zeros)
        auto* s = (SysDisc*)h;
        auto* out = (uint8_t*)buf;
        for (size_t i = 0; i < n; i++)
        {
            uint64_t a = s->pos + i;
            out[i] = a < s->head.size()                                    ? s->head[a]
                     : a >= s->dolAt && a - s->dolAt < s->dol.size() ? s->dol[a - s->dolAt]
                                                                         : 0;
        }
        s->pos += n;
        return n;
    };
    it.callbacks.filereader.close = [](void*) {};
    t_sysDisc = &d;
    char out[33] = {};
    bool ok = rc_hash_generate(out, RC_CONSOLE_GAMECUBE, &it) != 0;
    t_sysDisc = nullptr;
    if (ok) hash = out;
    return ok;
}

bool GameHash(std::string& hash, std::string& error)
{
    fs::path cache = fs::path(s_dataDir) / "disc" / "ra_hash.txt";
    {
        std::ifstream f(cache, std::ios::binary);
        std::string s;
        if (f && std::getline(f, s) && s.size() >= 32)
        {
            hash = s.substr(0, 32);
            return true;
        }
    }
    bool ok = false;
    if (!s_wii) ok = HashGameCubeFromFiles(s_dataDir, hash);
    else
    {
        fs::path image = Install_SourceImage(s_dataDir);
        if (image.empty())
        {
            error = "this Wii game was installed before RetroAchievements support, and the disc image it was installed "
                    "from isn't where it was: install it again to play it with achievements";
            return false;
        }
        ok = Install_RaHash(image, hash, error);
    }
    if (ok)
    {
        std::error_code ec;
        fs::create_directories(cache.parent_path(), ec);
        std::ofstream(cache, std::ios::binary) << hash;
    }
    else if (error.empty())
        error = "the game's files couldn't be read for its hash";
    return ok;
}

void OnGameLoaded(int result, const char* message, rc_client_t* client, void*)
{
    if (result != RC_OK)
    {
        if (result == RC_NO_GAME_LOADED)
            Notice_Post(NoticeKind::Warning, "RetroAchievements",
                        "RetroAchievements doesn't know this version of the game, so it has no achievements here.");
        else
            Notice_Post(NoticeKind::Warning, "RetroAchievements", std::format("The game's achievements couldn't be loaded: {}",
                                                                              message ? message : "unknown error"));
        return;
    }
    const rc_client_game_t* g = rc_client_get_game_info(client);
    rc_client_user_game_summary_t sum{};
    rc_client_get_user_game_summary(client, &sum);
    std::string title = g && g->title ? g->title : "the game";
    if (sum.num_core_achievements == 0)
    {
        Notice_Post(NoticeKind::Info, "RetroAchievements", std::format("{} has no achievements yet.", title));
        return;
    }
    SetStatus(std::format("{}: {} of {} unlocked", title, sum.num_unlocked_achievements, sum.num_core_achievements));
    Notice_PostImage(NoticeKind::Info, "RetroAchievements",
                     std::format("{}: {} of {} achievements unlocked ({} of {} points). Softcore mode.", title,
                                 sum.num_unlocked_achievements, sum.num_core_achievements, sum.points_unlocked, sum.points_core),
                     GameIconUrl(g));
    s_loaded = true;
}

void OnLoggedIn(int result, const char* message, rc_client_t* client, void*)
{
    if (result != RC_OK)
    {
        bool login = result == RC_INVALID_CREDENTIALS || result == RC_EXPIRED_TOKEN || result == RC_LOGIN_REQUIRED;
        Notice_Post(NoticeKind::Warning, "RetroAchievements",
                    login ? "The login has expired: log in again in the hub (Tools > RetroAchievements)."
                          : std::format("Couldn't log in: {}", message ? message : "unknown error"));
        return;
    }
    // the disc's hash (reading a Wii image takes a moment): off the callback's thread
    std::thread([client] {
        std::string hash, error;
        if (!GameHash(hash, error))
        {
            Notice_Post(NoticeKind::Warning, "RetroAchievements", "The game couldn't be identified: " + error);
            return;
        }
        LOG_INFO("RetroAchievements: the disc's hash is {}", hash);
        rc_client_begin_load_game(client, hash.c_str(), OnGameLoaded, nullptr);
    }).detach();
}
}   // namespace

std::vector<std::string> Achievements_Blockers()
{
    std::vector<std::string> out;
    std::string mods;
    for (const ModInfo& m : Mods_Loaded())
        if (m.enabled && m.forRelease) mods += (mods.empty() ? "" : ", ") + m.title;
    if (!mods.empty()) out.push_back("mods: " + mods);
    GeckoActive g = Gecko_Active();
    if (g.player) out.push_back(std::format("{} Gecko code{}", g.player, g.player == 1 ? "" : "s"));
    if (g.discList && mods.empty()) out.push_back("the disc's own code list (a modded disc)");
    // (an option that follows a setting, such as a widescreen code following Display >
    // Widescreen, only changes the picture: it doesn't count)
    int options = 0;
    for (uint32_t i = 0; i < GameOptions_Count(); i++)
    {
        const PPCGameOption& o = GameOptions_Get(i);
        if (GameOptions_IsOn(i) && !(o.setting && *o.setting)) options++;
    }
    if (options) out.push_back(std::format("{} game option{} (Properties > Settings)", options, options == 1 ? "" : "s"));
    return out;
}

void Achievements_StartGame(const std::string& gameId, const std::string& dataDir)
{
    RaAccount a = Achievements_Account();
    if (!a.enabled || a.token.empty() || Tas_Active()) return;
    std::vector<std::string> blockers = Achievements_Blockers();
    if (!blockers.empty())
    {
        std::string why;
        for (auto& b : blockers) why += "\n- " + b;
        Notice_Post(NoticeKind::Warning, "RetroAchievements are off",
                    "Achievements can't be earned while the game is changed by mods, codes or game options. On now:" + why);
        LOG_INFO("RetroAchievements: off for {}:{}", gameId, why);
        return;
    }
    s_dataDir = dataDir;
    // a Wii disc: its header's Wii magic word (0x18: 5D1C9EA3)
    std::vector<uint8_t> header;
    s_wii = ReadFile(fs::path(dataDir) / "disc" / "header.bin", header) && header.size() >= 0x1C && header[0x18] == 0x5D &&
            header[0x19] == 0x1C && header[0x1A] == 0x9E && header[0x1B] == 0xA3;
    s_client = rc_client_create(ReadMemory, ServerCallAsync);
    if (!s_client) return;
    rc_client_enable_logging(s_client, RC_CLIENT_LOG_LEVEL_INFO, OnLog);
    rc_client_set_event_handler(s_client, OnEvent);
    // softcore only (see achievements.h); set before the login, so nothing waits for a reset
    rc_client_set_hardcore_enabled(s_client, 0);
    rc_client_begin_login_with_token(s_client, a.user.c_str(), a.token.c_str(), OnLoggedIn, nullptr);
    // while the game is paused no frames come: rcheevos still wants to hear from us about
    // once a second (pings, unlocks waiting to be sent)
    std::thread([] {
        for (;;)
        {
            Platform_SleepMs(1000);
            if (Platform_TickMs() - s_lastFrame.load() > 1000) rc_client_idle(s_client);
        }
    }).detach();
}

void Achievements_OnFrame()
{
    if (!s_loaded.load(std::memory_order_relaxed)) return;
    s_lastFrame = Platform_TickMs();
    rc_client_do_frame(s_client);
}

std::string Achievements_Status()
{
    std::lock_guard lk(s_statusLock);
    return s_status;
}
