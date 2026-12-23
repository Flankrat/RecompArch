// SPDX-License-Identifier: GPL-3.0-or-later
// The table of consoles (consoles.h).
#include "consoles.h"
#include "app_info.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace
{
struct Row
{
    bool built;   // this program has the console
    ConsoleInfo info;
};
const Row kRows[] = {
    { AppInfo::kHasGameCube,
      { "gc", "GameCube", "", { 0.55f, 0.45f, 0.85f }, false, PlayerKey::Wii, "wii", "ISO, RVZ, WIA, CISO, GCZ" } },
    { AppInfo::kHasWii,
      { "wii", "Wii", "", { 0.45f, 0.75f, 0.95f }, true, PlayerKey::Wii, "wii", "ISO, WBFS, RVZ, WIA, CISO, GCZ" } },
    { AppInfo::kHasXbox360,
      { "x360", "Xbox 360", "x360", { 0.50f, 0.85f, 0.35f }, true, PlayerKey::Xbox360, "",
        "ISO, or the folder of an extracted disc (its default.xex)" } },
    { AppInfo::kHasXbox,
      { "xbox", "Xbox", "xbox", { 0.30f, 0.65f, 0.30f }, false, PlayerKey::Xbox360, "",
        "ISO, or the folder of an extracted disc (its default.xbe)" } },
    // (one family plays both; install/rom_games.cpp has the same names and colours, and how their files are told apart)
    { AppInfo::kHasGameBoy,
      { "gb", "Game Boy", "gb", { 0.62f, 0.70f, 0.30f }, false, PlayerKey::Wii, "", "GB, GBC" } },
    { AppInfo::kHasGameBoy,
      { "gbc", "Game Boy Color", "gb", { 0.80f, 0.45f, 0.75f }, false, PlayerKey::Wii, "", "GB, GBC" } },
    // (install/rom_games.cpp has the same name and colour; no key, and art.gametdb.com has no Genesis covers)
    { AppInfo::kHasGenesis,
      { "md", "Genesis", "md", { 0.35f, 0.45f, 0.80f }, false, PlayerKey::Wii, "", "MD, GEN, BIN" } },
};

const std::vector<const ConsoleInfo*>& Built()
{
    static const std::vector<const ConsoleInfo*> list = [] {
        std::vector<const ConsoleInfo*> v;
        for (const Row& r : kRows)
            if (r.built) v.push_back(&r.info);
        std::sort(v.begin(), v.end(), [](const ConsoleInfo* a, const ConsoleInfo* b) { return std::strcmp(a->name, b->name) < 0; });
        return v;
    }();
    return list;
}
}   // namespace

size_t Consoles_Count() { return Built().size(); }
const ConsoleInfo& Consoles_At(size_t i) { return *Built()[i]; }

const ConsoleInfo* Console_Find(const std::string& id)
{
    for (const ConsoleInfo* c : Built())
        if (id == c->id) return c;
    return nullptr;
}

const ConsoleInfo* Console_ByName(const std::string& name)
{
    for (const ConsoleInfo* c : Built())
        if (name == c->name) return c;
    return nullptr;
}

std::string Console_Name(const char* id)
{
    if (!id) return {};
    const ConsoleInfo* c = Console_Find(id);
    return c ? c->name : id;
}
