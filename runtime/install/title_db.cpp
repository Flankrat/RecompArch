// SPDX-License-Identifier: GPL-2.0-or-later
// Game titles by disc ID (title_db.h), as Dolphin's Core/TitleDatabase.cpp.
#include "title_db.h"

#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

namespace fs = std::filesystem;

namespace
{
struct BuiltInTitles
{
    const char* language;   // "en", "ja", "zh_TW", ...
    const char* text;       // the file's lines
};
#include "titles.inc"   // (kBuiltInTitles: cmake/titles.cmake)

using TitleMap = std::map<std::string, std::string>;

std::mutex s_mutex;
int s_language = 1;
fs::path s_userDir;
bool s_userLoaded = false;
TitleMap s_user;
std::map<std::string, TitleMap> s_lists;   // by language, read the first time they're asked

std::string Trim(const std::string& s)
{
    size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// "ID = Title" lines, as Dolphin's LoadMap: split at the first '=', trimmed, IDs of fewer than
// 4 characters left out (the "TITLES = ..." heading line), the first line for an ID kept
void Parse(std::istream& in, TitleMap& out)
{
    std::string line;
    while (std::getline(in, line))
    {
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string id = Trim(line.substr(0, eq)), title = Trim(line.substr(eq + 1));
        if (id.size() < 4 || title.empty()) continue;
        out.emplace(id, title);
    }
}

const TitleMap& List(const char* language)
{
    auto it = s_lists.find(language);
    if (it != s_lists.end()) return it->second;
    TitleMap& m = s_lists[language];
    for (const BuiltInTitles& t : kBuiltInTitles)
        if (!strcmp(t.language, language))
        {
            std::istringstream in(t.text);
            Parse(in, m);
        }
    return m;
}

// The list's language for this disc, as Dolphin's GetLanguageAdjustedForRegion with the
// region from the ID's country letter (CountryCodeToRegion): NTSC-J Japanese, NTSC-K Korean
// (Wii only: a GameCube K/Q/T disc is NTSC-J), else the setting, with Japanese read as English
const char* LanguageFor(const std::string& gameId)
{
    static const char* const kLanguages[] = { "ja", "en", "de", "fr", "es", "it", "nl" };
    char c = gameId.size() > 3 ? gameId[3] : 'E';
    bool wii = !gameId.empty() && (gameId[0] == 'R' || gameId[0] == 'S');
    if (c == 'J' || c == 'W' || (!wii && (c == 'K' || c == 'Q' || c == 'T'))) return "ja";
    if (c == 'K' || c == 'Q' || c == 'T') return "ko";
    int l = s_language >= 1 && s_language <= 6 ? s_language : 1;
    return kLanguages[l];
}
}   // namespace

void TitleDb_Setup(int language, const fs::path& userDir)
{
    std::lock_guard lk(s_mutex);
    s_language = language;
    s_userDir = userDir;
    s_userLoaded = false;
    s_user.clear();
}

std::string TitleDb_Name(const std::string& gameId)
{
    if (gameId.size() < 4) return {};
    std::lock_guard lk(s_mutex);
    // the player's own list (Dolphin's Load/wiitdb.txt, else Load/titles.txt)
    if (!s_userLoaded && !s_userDir.empty())
    {
        s_userLoaded = true;
        for (const char* name : { "wiitdb.txt", "titles.txt" })
        {
            std::ifstream f(s_userDir / "Load" / name);
            if (f) Parse(f, s_user);
            if (!s_user.empty()) break;
        }
    }
    if (auto it = s_user.find(gameId); it != s_user.end()) return it->second;
    for (const char* language : { LanguageFor(gameId), "en" })
    {
        const TitleMap& m = List(language);
        if (auto it = m.find(gameId); it != m.end()) return it->second;
    }
    return {};
}
