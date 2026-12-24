// SPDX-License-Identifier: GPL-3.0-or-later
// The library families' settings rows (family_settings.h).
#include "family/family_settings.h"

// (MIT headers holding only the rows: nothing of the families' code)
#include "../../cores/x360/host/x360_settings.h"
#include "../../cores/xbox/host/xbox_settings.h"
#include "gameboy/gb_settings.h"
#include "gameboy/gba_settings.h"
#include "retro_mesen/nes_settings.h"
#include "retro_mesen/snes_settings.h"
#include "retro_sega/md_settings.h"
#include "retro_vb/vb_settings.h"
#include "ps1/ps1_family_settings.h"
#include "nds/nds_settings.h"
#include "install/library_consoles.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <iterator>

namespace
{
const FamilySettingsTable kTables[] = {
    { "x360", "x360", "Xbox 360", kRaX360Settings, RA_X360_SETTING_COUNT },
    { "xbox", "xbox", "Xbox", kRaXboxSettings, RA_XBOX_SETTING_COUNT },
    { "gb", "gb", "Game Boy", kRaGbSettings, RA_GB_SETTING_COUNT },
    { RA_GBA_FAMILY, "gba", "Game Boy Advance", kRaGbaSettings, RA_GBA_SETTING_COUNT },
    { "nes", "nes", "NES", kRaNesSettings, RA_NES_SETTING_COUNT },
    { "snes", "snes", "SNES", kRaSnesSettings, RA_SNES_SETTING_COUNT },
    { "md", "md", "Genesis", kRaMdSettings, RA_MD_SETTING_COUNT },
    { "vb", "vb", "Virtual Boy", kRaVbSettings, RA_VB_SETTING_COUNT },
    { "ps1", "ps1", "PlayStation", kRaPs1Settings, RA_PS1_SETTING_COUNT },
    { "nds", "nds", "Nintendo DS", kNdsSettings, (uint32_t)(sizeof(kNdsSettings) / sizeof(kNdsSettings[0])) },
};

// Those, and the consoles' whose family is a library beside the program (install/library_consoles.h)
const std::vector<FamilySettingsTable>& Tables()
{
    static const std::vector<FamilySettingsTable> all = [] {
        std::vector<FamilySettingsTable> v(std::begin(kTables), std::end(kTables));
        for (size_t i = 0; const LibraryConsole* c = LibraryConsole_At(i); i++)
            if (c->settingCount) v.push_back({ c->rom.family, c->rom.console, c->rom.name, c->settings, c->settingCount });
        return v;
    }();
    return all;
}

std::string Lower(std::string s)
{
    for (char& ch : s) ch = (char)std::tolower((unsigned char)ch);
    return s;
}

// The whole text as a number
bool Number(const std::string& text, double& out)
{
    if (text.empty()) return false;
    char* end = nullptr;
    out = std::strtod(text.c_str(), &end);
    return end && *end == '\0' && std::isfinite(out);
}
}  // namespace

const FamilySettingsTable* FamilySettings_Tables(size_t& count)
{
    count = Tables().size();
    return Tables().data();
}

const FamilySettingsTable* FamilySettings_ForId(const std::string& id)
{
    for (const FamilySettingsTable& t : Tables())
        if (id == t.id) return &t;
    return nullptr;
}

const FamilySettingsTable* FamilySettings_ForConsole(const char* console)
{
    if (!console) return nullptr;
    for (const FamilySettingsTable& t : Tables())
        if (std::strcmp(console, t.console) == 0) return &t;
    return nullptr;
}

const RaSetting* FamilySettings_Row(const std::string& fullKey)
{
    const size_t dot = fullKey.find('.');
    if (dot == std::string::npos) return nullptr;
    const FamilySettingsTable* t = FamilySettings_ForId(fullKey.substr(0, dot));
    if (!t) return nullptr;
    const std::string key = fullKey.substr(dot + 1);
    for (uint32_t i = 0; i < t->count; i++)
        if (key == t->rows[i].key) return &t->rows[i];
    return nullptr;
}

std::vector<std::pair<std::string, std::string>> FamilySettings_Choices(const RaSetting& row)
{
    std::vector<std::pair<std::string, std::string>> out;
    if (!row.choices) return out;
    for (const char* p = row.choices;;)
    {
        const char* bar = std::strchr(p, '|');
        std::string item = bar ? std::string(p, bar) : std::string(p);
        const size_t eq = item.find('=');
        if (eq == std::string::npos) out.emplace_back(item, item);
        else out.emplace_back(item.substr(0, eq), item.substr(eq + 1));
        if (!bar) break;
        p = bar + 1;
    }
    return out;
}

bool FamilySettings_Normalise(const RaSetting& row, std::string& value)
{
    double v = 0;
    switch (row.type)
    {
    case RA_SETTING_BOOL:
    {
        const std::string l = Lower(value);
        if (l == "1" || l == "true" || l == "on" || l == "yes") value = "1";
        else if (l == "0" || l == "false" || l == "off" || l == "no") value = "0";
        else return false;
        return true;
    }
    case RA_SETTING_INT:
        if (!Number(value, v)) return false;
        value = std::to_string((long long)std::llround(std::clamp(v, row.min, row.max)));
        return true;
    case RA_SETTING_FLOAT:
        if (!Number(value, v)) return false;
        value = std::format("{}", std::clamp(v, row.min, row.max));
        return true;
    case RA_SETTING_CHOICE:
        for (const auto& [choice, label] : FamilySettings_Choices(row))
            if (choice == value) return true;
        return false;
    case RA_SETTING_TEXT: return true;
    default: return false;
    }
}

std::string FamilySettings_Value(const std::map<std::string, std::string>& stored, const std::string& fullKey)
{
    const RaSetting* row = FamilySettings_Row(fullKey);
    auto it = stored.find(fullKey);
    if (!row) return it != stored.end() ? it->second : std::string();
    if (it != stored.end())
    {
        std::string v = it->second;
        if (FamilySettings_Normalise(*row, v)) return v;
    }
    return row->def ? row->def : "";
}
