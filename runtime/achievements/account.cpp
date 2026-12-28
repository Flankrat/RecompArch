// SPDX-License-Identifier: GPL-3.0-or-later
// The RetroAchievements account the games log in with (achievements.h): its file, and its name kept out of
// the log.
#include "achievements.h"
#include "../log.h"
#include "../platform/platform.h"
#include "../platform/save_file.h"

#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <utility>

namespace fs = std::filesystem;

namespace
{
// (held from the reading to the writing: a login that ends while the player switches achievements on or off
// must not be written over with what was there before it)
std::mutex s_lock;

fs::path AccountFile() { return Platform_UserDir() / "retroachievements.ini"; }

// (Windows: the player's folder is his own already)
void OwnersOnly(const fs::path& file)
{
#ifdef _WIN32
    (void)file;
#else
    std::error_code ec;
    fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write, ec);
#endif
}

// Whole or not at all, and readable by the player's own account only: the token is as good as the password
bool Save(const RaAccount& a)
{
    const std::string text = std::format(
        "; RetroAchievements (runtime/achievements/achievements.h): the account games log in with.\n"
        "; The token stands for the password, which isn't kept; Log out in the hub forgets it.\n"
        "enabled = {}\nuser = {}\ntoken = {}\n",
        a.enabled ? "true" : "false", a.user, a.token);
    const fs::path file = AccountFile();
    fs::path beside = file;
    beside += ".tmp";
    std::error_code ec;
    fs::remove(beside, ec);
    {
        std::ofstream make(beside, std::ios::binary | std::ios::trunc);   // (empty, so that nobody reads it before the next line)
        if (!make) return false;
    }
    OwnersOnly(beside);
    {
        std::ofstream f(beside, std::ios::binary | std::ios::app);
        f.write(text.data(), (std::streamsize)text.size());
        f.close();
        if (!f)
        {
            fs::remove(beside, ec);
            return false;
        }
    }
    std::string why;
    if (SaveFile_Commit(beside, file, &why))
    {
        OwnersOnly(file);   // (it takes over the rights of the file it replaces)
        return true;
    }
    LOG_WARN("RetroAchievements: the login couldn't be saved ({})", why);
    return false;
}

RaAccount Read()
{
    RaAccount a;
    if (static bool once = false; !std::exchange(once, true)) OwnersOnly(AccountFile());   // (written by an older version)
    std::ifstream f(AccountFile(), std::ios::binary);
    std::string line;
    while (std::getline(f, line))
    {
        if (line.empty() || line[0] == ';') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const auto trim = [](std::string s) {
            while (!s.empty() && (s.back() == ' ' || s.back() == '\r' || s.back() == '\t')) s.pop_back();
            const size_t b = s.find_first_not_of(" \t");
            return b == std::string::npos ? std::string() : s.substr(b);
        };
        const std::string key = trim(line.substr(0, eq)), val = trim(line.substr(eq + 1));
        if (key == "enabled") a.enabled = val == "true" || val == "1";
        else if (key == "user") a.user = val;
        else if (key == "token") a.token = val;
    }
    return a;
}
}   // namespace

RaAccount Achievements_Account()
{
    std::lock_guard lk(s_lock);
    return Read();
}

void Achievements_SetEnabled(bool on)
{
    std::lock_guard lk(s_lock);
    RaAccount a = Read();
    a.enabled = on;
    Save(a);
}

void Achievements_Logout()
{
    std::lock_guard lk(s_lock);
    RaAccount a = Read();
    a.token.clear();
    Save(a);
    LOG_INFO("RetroAchievements: logged out");
}

bool Achievements_KeepLogin(const std::string& user, const std::string& token)
{
    std::lock_guard lk(s_lock);
    // (one line each: what the server sends can't add a line of its own to the file)
    const auto line = [](const std::string& s) { return s.substr(0, s.find_first_of("\r\n")); };
    return Save({ true, line(user), line(token) });
}

std::string Achievements_WithoutName(const std::string& message, const char* displayName)
{
    std::string out = message;
    const auto hide = [&](const std::string& name) {
        if (name.size() < 3) return;
        for (size_t at = 0; (at = out.find(name, at)) != std::string::npos; at += 6) out.replace(at, name.size(), "<user>");
    };
    // (rcheevos' lines about a login are the only ones with a name, and a login's first one comes before
    // it knows the display name: there everything but the words around it goes)
    for (const auto& [before, after] : { std::pair{ "", " logged in successfully" }, { "Attempting to log in ", " (with " }, { "Logging ", " out" } })
    {
        const std::string b = before, a = after;
        const size_t end = out.rfind(a);
        if (end != std::string::npos && out.starts_with(b) && end >= b.size()) return out.replace(b.size(), end - b.size(), "<user>");
    }
    hide(displayName ? displayName : "");
    hide(Achievements_Account().user);
    return out;
}
