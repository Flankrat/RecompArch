// SPDX-License-Identifier: GPL-3.0-or-later
// What the parts of recomparch_locked_test share (main.cpp).
#pragma once
#include "install/install.h"
#include "install/locked_games.h"
#include "install/player_key.h"
#include "install/player_key_named.h"
#include "install/rom_games.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

extern int g_checks, g_failed;
#define CHECK(x) (++g_checks, (x) ? (void)0 : (void)(++g_failed, printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x)))

namespace locked_test
{
using Data = std::vector<uint8_t>;
std::filesystem::path Root();                                       // this run's own folder
std::filesystem::path Write(const std::filesystem::path& file, const Data& data);
Data Read(const std::filesystem::path& file);
// The player's key file for this console, made of these (made-up) values
bool SaveKeys(PlayerKey which, const NamedKeys& keys);
// Whose key file the lists of found games name for this file (Install_NeedsKey); "": none is missing. Then the ID and name are there too
inline std::string NamesKey(const std::filesystem::path& file)
{
    std::string id, title;
    const std::string console = Install_NeedsKey(file, id, title);
    if (console.empty() ? !id.empty() || !title.empty() : id != Install_GameId(file) || title != Install_GameTitle(file)) return "wrong ID or name";
    const RomConsole* row = RomConsole_OfId(id);
    return console.empty() || (row && console == row->name) ? console : "not the console's name in the hub: " + console;
}
void NoKeys();                                                      // takes every key file away

struct Installed
{
    InstallResult result = InstallResult::Ok;
    std::string error;
    InstallQuestion question;
    std::filesystem::path to;   // where it went
    uint64_t done = 0, total = 0;
};
// Installs a file as the hub does (its ID names the folder). cancel: from the start on
Installed Install(const std::filesystem::path& file, const InstallAnswers& answers = {}, bool cancel = false);
// The install is there, passes the check, and its main file is this
bool Good(const Installed& i, const Data& main);
// It failed with these words, and nothing is left of it. asks: what the player is asked for
bool Failed(const Installed& i, const std::string& words, InstallNeeds asks = InstallNeeds::Nothing);
// Whether any file of the install holds these bytes (a key or a licence that was kept)
bool Holds(const std::filesystem::path& folder, const Data& secret);
// From Start() on every block of memory that is given back is searched for these bytes. Left(): how many had one of them
struct Watch
{
    explicit Watch(std::vector<Data> secrets);
    ~Watch();
    void Start();   // (a step of its own: the lists that the secrets came in are given back before it)
    int Left() const;
};
// The digits of a value, as a key file has them
Data Hex(const Data& value, bool upper);
// It failed because this console's key file isn't there yet
bool WantsKey(const Installed& i, PlayerKey which);
// A param.sfo with this TITLE
Data Sfo(const std::string& title);

void Ps3();
void Vita();
void WiiU();
void N3ds();
void Psp();
}