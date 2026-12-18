// SPDX-License-Identifier: GPL-2.0-or-later
// recomparch_steam_test: checks "Add to Steam" (runtime/steam_shortcuts.cpp) on made-up Steam
// folders in a temporary folder of its own: Steam's binary VDF read and written back byte for
// byte, a shortcut added once and updated (not added again) the next time, its app id, the
// accounts found under userdata/ (not "0"), the backups of the player's file, the cover copied
// to grid/, a damaged file left alone, and Steam running refused by the hub's caller.
// Usage: recomparch_steam_test   (exit code 0 when every check passes)
#include "steam_shortcuts.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using steam::Node;

static int s_failed = 0, s_checks = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        s_checks++;                                                                   \
        if (!(cond)) { s_failed++; printf("FAILED line %d: %s\n", __LINE__, #cond); } \
    } while (0)

static std::vector<uint8_t> ReadAll(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

static void WriteAll(const fs::path& p, const std::vector<uint8_t>& d)
{
    std::ofstream f(p, std::ios::binary);
    f.write((const char*)d.data(), (std::streamsize)d.size());
}

// A shortcuts.vdf as Steam writes it, with one game the player added themselves (bytes put
// together by hand, not with the code under test)
static std::vector<uint8_t> SteamFile()
{
    std::vector<uint8_t> d;
    auto key = [&](uint8_t type, const char* k) { d.push_back(type); d.insert(d.end(), k, k + strlen(k) + 1); };
    auto str = [&](const char* k, const char* v) { key(1, k); d.insert(d.end(), v, v + strlen(v) + 1); };
    auto i32 = [&](const char* k, uint32_t v) { key(2, k); for (int b = 0; b < 4; b++) d.push_back((uint8_t)(v >> (8 * b))); };
    key(0, "shortcuts");
    key(0, "0");
    i32("appid", 0x8123ABCD);
    str("AppName", "Some Other Game");
    str("Exe", "\"C:\\Games\\Other\\other.exe\"");
    str("StartDir", "\"C:\\Games\\Other\\\"");
    str("icon", "");
    str("LaunchOptions", "-fullscreen");
    i32("IsHidden", 0);
    i32("LastPlayTime", 1765000000);
    key(7, "SomeNewerKey");
    for (int b = 0; b < 8; b++) d.push_back((uint8_t)(0x11 * (b + 1)));
    key(0, "tags");
    str("0", "Favorites");
    d.push_back(8);   // tags
    d.push_back(8);   // "0"
    d.push_back(8);   // shortcuts
    d.push_back(8);   // the file
    return d;
}

static steam::Shortcut Melee(const std::string& exe)
{
    steam::Shortcut s;
    s.name = "Super Smash Bros. Melee";
    s.exe = exe;
    s.startDir = exe.substr(0, exe.find_last_of("\\/"));   // (a Windows path on any system)
    s.launchOptions = "--data \"C:\\Games\\RecompArch\\games\\Melee\\game\\GALE01\" --play";
    s.icon = "C:\\Games\\RecompArch\\games\\Melee\\game_code\\melee.png";
    return s;
}

static void TestFormat()
{
    // read and written back: the same bytes (a 64-bit key and the player's tags too)
    std::vector<uint8_t> file = SteamFile();
    std::vector<Node> top;
    std::string why;
    CHECK(steam::ParseVdf(file, top, why));
    CHECK(top.size() == 1 && top[0].key == "shortcuts" && top[0].kids.size() == 1);
    const Node& other = top[0].kids[0];
    CHECK(other.Find("appname") && other.Find("appname")->str == "Some Other Game");   // (keys: any case)
    CHECK(other.Find("appid")->i32 == 0x8123ABCD);
    CHECK(other.Find("SomeNewerKey")->u64 == 0x8877665544332211ull);
    CHECK(other.Find("tags")->kids.size() == 1 && other.Find("tags")->kids[0].str == "Favorites");
    CHECK(steam::WriteVdf(top) == file);

    // a file cut short or with a type no Steam writes: refused, nothing read
    std::vector<uint8_t> cut(file.begin(), file.begin() + 40);
    CHECK(!steam::ParseVdf(cut, top, why) && top.empty() && !why.empty());
    std::vector<uint8_t> odd = file;
    odd[0] = 5;
    CHECK(!steam::ParseVdf(odd, top, why));
    // an empty file: no keys (a new file gets "shortcuts")
    CHECK(steam::ParseVdf({}, top, why) && top.empty());
}

static void TestAdd()
{
    // the app id: CRC-32 of the quoted exe and the name, top bit set (as Steam's; worked out
    // with Python's zlib.crc32 for these two)
    CHECK(steam::ShortcutAppId(Melee("C:\\Games\\RecompArch\\RecompArch.exe")) == 0xC6917974u);
    steam::Shortcut deck;
    deck.exe = "/home/deck/RecompArch/RecompArch";
    deck.name = "Melee";
    CHECK(steam::ShortcutAppId(deck) == 0x9A0341C8u);

    std::vector<Node> top;
    std::string why;
    CHECK(steam::ParseVdf(SteamFile(), top, why));
    steam::Shortcut s = Melee("C:\\Games\\RecompArch\\RecompArch.exe");
    bool updated = true;
    uint32_t id = steam::AddShortcut(top, s, updated);
    CHECK(!updated && id == 0xC6917974u);
    CHECK(top[0].kids.size() == 2 && top[0].kids[1].key == "1");
    const Node& e = top[0].kids[1];
    CHECK(e.Find("Exe")->str == "\"C:\\Games\\RecompArch\\RecompArch.exe\"");
    CHECK(e.Find("StartDir")->str == "\"C:\\Games\\RecompArch\"");
    CHECK(e.Find("LaunchOptions")->str == s.launchOptions);
    CHECK(e.Find("appid")->i32 == id && e.Find("AllowOverlay")->i32 == 1 && e.Find("tags"));
    CHECK(top[0].kids[0].Find("AppName")->str == "Some Other Game");   // (the player's own kept)

    // the same game again (the player's changes in Steam since: hidden, a new name of its own
    // id): updated, not added twice; another game: a new entry
    top[0].kids[1].SetInt("IsHidden", 1);
    s.name = "Melee";
    id = steam::AddShortcut(top, s, updated);
    CHECK(updated && top[0].kids.size() == 2);
    CHECK(top[0].kids[1].Find("AppName")->str == "Melee" && top[0].kids[1].Find("IsHidden")->i32 == 1);
    CHECK(id == 0xC6917974u);   // (the id it had: its pictures in grid/ keep working)
    steam::Shortcut other = Melee("C:\\Games\\RecompArch\\RecompArch.exe");
    other.launchOptions = "--data \"C:\\Games\\RecompArch\\games\\SuperPaperMario\\game\\R8PE01\" --play";
    steam::AddShortcut(top, other, updated);
    CHECK(!updated && top[0].kids.size() == 3 && top[0].kids[2].key == "2");

    // no file yet: one with just this
    std::vector<Node> none;
    steam::AddShortcut(none, s, updated);
    CHECK(none.size() == 1 && none[0].key == "shortcuts" && none[0].kids.size() == 1 && none[0].kids[0].key == "0");
}

static void TestAccounts(const fs::path& tmp)
{
    // a made-up Steam: two accounts, Steam's own "0" and a stray file
    fs::path root = tmp / "Steam";
    fs::create_directories(root / "userdata" / "11111" / "config");
    fs::create_directories(root / "userdata" / "22222");
    fs::create_directories(root / "userdata" / "0" / "config");
    fs::create_directories(root / "userdata" / "notes");
#ifdef _WIN32
    _putenv_s("RECOMP_STEAM_DIR", root.string().c_str());
#else
    setenv("RECOMP_STEAM_DIR", root.string().c_str(), 1);
#endif
    std::vector<fs::path> dirs = steam::UserConfigDirs();
    CHECK(dirs.size() == 2);
    CHECK(fs::is_directory(root / "userdata" / "22222" / "config"));   // (made: an account that hasn't one yet)
    CHECK(!steam::SteamRunning());   // (RECOMP_STEAM_RUNNING unset)

    // account 11111 has the player's file; 22222 none
    fs::path f1 = root / "userdata" / "11111" / "config" / "shortcuts.vdf";
    WriteAll(f1, SteamFile());
    fs::path cover = tmp / "GALE01.png";
    WriteAll(cover, { 0x89, 'P', 'N', 'G' });
    steam::Shortcut s = Melee("C:\\Games\\RecompArch\\RecompArch.exe");
    steam::AddResult r = steam::AddToAll(s, dirs, cover);
    CHECK(r.error.empty() && r.users == 2 && r.added == 2 && r.updated == 0 && r.appId == 0xC6917974u);
    CHECK(ReadAll(fs::path(f1.string() + ".before-recomparch")) == SteamFile());
    CHECK(ReadAll(fs::path(f1.string() + ".bak")) == SteamFile());
    std::vector<Node> top;
    std::string why;
    CHECK(steam::ParseVdf(ReadAll(f1), top, why) && top[0].kids.size() == 2);
    fs::path f2 = root / "userdata" / "22222" / "config" / "shortcuts.vdf";
    CHECK(steam::ParseVdf(ReadAll(f2), top, why) && top[0].kids.size() == 1);
    CHECK(fs::exists(root / "userdata" / "11111" / "config" / "grid" / (std::to_string(r.appId) + "p.png")));

    // again: updated; the first backup kept as it was, the cover the player may have changed kept
    WriteAll(root / "userdata" / "11111" / "config" / "grid" / (std::to_string(r.appId) + "p.png"), { 1, 2, 3 });
    r = steam::AddToAll(s, dirs, cover);
    CHECK(r.error.empty() && r.users == 2 && r.updated == 2 && r.added == 0);
    CHECK(ReadAll(fs::path(f1.string() + ".before-recomparch")) == SteamFile());
    CHECK(ReadAll(root / "userdata" / "11111" / "config" / "grid" / (std::to_string(r.appId) + "p.png")) ==
          std::vector<uint8_t>({ 1, 2, 3 }));
    CHECK(steam::ParseVdf(ReadAll(f1), top, why) && top[0].kids.size() == 2);

    // a damaged file: left exactly as it was, said, the other account still done
    std::vector<uint8_t> bad = { 0, 's', 'h', 'o' };
    WriteAll(f1, bad);
    r = steam::AddToAll(s, dirs, cover);
    CHECK(!r.error.empty() && r.users == 1);
    CHECK(ReadAll(f1) == bad);
    CHECK(!fs::exists(fs::path(f1.string() + ".recomparch-new")));

    // no Steam
    r = steam::AddToAll(s, {}, cover);
    CHECK(r.users == 0 && !r.error.empty());
}

int main()
{
    fs::path tmp = fs::temp_directory_path() / ("recomparch_steam_test_" + std::to_string((unsigned)std::rand()));
    fs::create_directories(tmp);
    TestFormat();
    TestAdd();
    TestAccounts(tmp);
    std::error_code ec;
    fs::remove_all(tmp, ec);   // (the test's own folder)
    printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
